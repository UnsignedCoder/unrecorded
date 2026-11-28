/**
 * Server authentication (ADR-0190): the server's identity key signs the client's nonce on
 * POST /v1/server-auth and on the socket (server_auth -> server_proof) before hello, bound to the
 * context, the server id, the room and the TLS certificates the front end serves.
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createHash, generateKeyPairSync, randomBytes, verify, X509Certificate, createPublicKey } from 'node:crypto';
import { mkdtempSync, mkdirSync, writeFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { createRoom, rest, startServer, TestClient, teardown, Identity } from './helpers.ts';
import { ServerIdentity, TlsCertSource, serverAuthSigningInput, keyFingerprint, SERVER_AUTH_PREFIX } from '../src/identity/ServerIdentity.ts';
import { Protocol } from '../src/protocol/Protocol.ts';
import { makeDevPki } from '../deploy/make-tls.ts';

const protocol = new Protocol();

function identity(serverId = 'eu-1', certDir?: string): ServerIdentity {
  const { privateKey } = generateKeyPairSync('ed25519');
  return new ServerIdentity(privateKey, serverId, certDir ? new TlsCertSource(certDir) : null);
}

/** Verifies a proof the way the client does (JamServerAuth on the C++ side). */
function proofValid(p: { server_id: string; public_key: string; tls_cert_sha256: string[]; signature: string }, context: 'rest' | 'ws', sessionId: string, nonce: string): boolean {
  const key = createPublicKey({ key: { kty: 'OKP', crv: 'Ed25519', x: p.public_key }, format: 'jwk' });
  return verify(null, serverAuthSigningInput(context, p.server_id, sessionId, nonce, p.tls_cert_sha256), key, Buffer.from(p.signature, 'base64url'));
}

const nonce = (): string => randomBytes(32).toString('base64url');

test('signing input: exact bytes, domain-separated from the client hello', () => {
  const input = serverAuthSigningInput('ws', 'eu-1', 'SESSIONSESSIONSESSION1', 'NONCE', ['aa', 'bb']).toString('utf8');
  assert.equal(input, 'unrecorded-jam-server-auth-v1\nws\neu-1\nSESSIONSESSIONSESSION1\nNONCE\naa,bb');
  assert.equal(serverAuthSigningInput('rest', 'us-1', '', 'N', []).toString('utf8'), 'unrecorded-jam-server-auth-v1\nrest\nus-1\n\nN\n');
  assert.ok(!SERVER_AUTH_PREFIX.startsWith('unrecorded-jam-v1'));
});

test('ServerIdentity: proofs verify, and only for their own context, room, nonce and server id', () => {
  const id = identity('eu-1');
  const n = nonce();
  const p = id.Prove('ws', 'abcdefghijklmnopqrstuv', n);
  assert.equal(p.server_id, 'eu-1');
  assert.equal(p.public_key, id.PublicKey);
  assert.deepEqual(p.tls_cert_sha256, []);
  assert.ok(protocol.ValidateDefinition('common.schema.json', 'ServerProof', p).ok);
  assert.ok(proofValid(p, 'ws', 'abcdefghijklmnopqrstuv', n));
  assert.ok(!proofValid(p, 'rest', 'abcdefghijklmnopqrstuv', n), 'context');
  assert.ok(!proofValid(p, 'ws', 'bbcdefghijklmnopqrstuv', n), 'room');
  assert.ok(!proofValid(p, 'ws', 'abcdefghijklmnopqrstuv', nonce()), 'nonce');
  assert.ok(!proofValid({ ...p, server_id: 'us-1' }, 'ws', 'abcdefghijklmnopqrstuv', n), 'server id');
  assert.match(id.Fingerprint(), /^[0-9a-f]{4} [0-9a-f]{4} [0-9a-f]{4} [0-9a-f]{4}$/);
  assert.equal(keyFingerprint(id.PublicKey), id.Fingerprint());
});

test('ServerIdentity: refuses non-Ed25519 keys and bad server ids', () => {
  const ec = generateKeyPairSync('ec', { namedCurve: 'P-256' }).privateKey;
  assert.throws(() => new ServerIdentity(ec, 'eu-1'));
  const ed = generateKeyPairSync('ed25519');
  assert.throws(() => new ServerIdentity(ed.publicKey, 'eu-1'));
  assert.throws(() => new ServerIdentity(ed.privateKey, 'EU 1'));
  assert.throws(() => new ServerIdentity(ed.privateKey, ''));
});

test('TlsCertSource: hashes the leaf of each .crt under the directory, keeps a renewed one for a while', () => {
  const dir = mkdtempSync(join(tmpdir(), 'jam-certs-'));
  try {
    const site = join(dir, 'acme-v02.api.letsencrypt.org-directory', '52.19.60.1');
    mkdirSync(site, { recursive: true });
    const first = makeDevPki(['52.19.60.1'], 7);
    // Caddy stores the leaf first, then the chain.
    writeFileSync(join(site, '52.19.60.1.crt'), first.serverCert + first.ca);
    writeFileSync(join(site, '52.19.60.1.key'), first.serverKey);
    writeFileSync(join(site, '52.19.60.1.json'), '{}');
    const leaf1 = createHash('sha256').update(new X509Certificate(first.serverCert).raw).digest('hex');
    const src = new TlsCertSource(dir, 0, 1000);
    assert.deepEqual(src.Hashes(1_000_000), [leaf1]);

    const second = makeDevPki(['52.19.60.1'], 7);
    writeFileSync(join(site, '52.19.60.1.crt'), second.serverCert + second.ca);
    const leaf2 = createHash('sha256').update(new X509Certificate(second.serverCert).raw).digest('hex');
    assert.deepEqual(src.Hashes(1_000_500), [leaf2, leaf1], 'the renewed certificate first, the previous one still listed');
    assert.deepEqual(src.Hashes(1_002_000), [leaf2], 'the previous one is dropped after keepMs');
    assert.deepEqual(new TlsCertSource(join(dir, 'missing')).Hashes(), []);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

test('POST /v1/server-auth: a signed statement over the nonce (context rest); 404 without a key', async () => {
  const id = identity('us-1');
  const s = await startServer({ serverIdentity: id });
  const n = nonce();
  const r = await rest(s, 'POST', '/v1/server-auth', { nonce: n });
  assert.equal(r.status, 200);
  assert.ok(protocol.ValidateRest('ServerAuthResponse', r.body).ok);
  assert.equal(r.body.public_key, id.PublicKey);
  assert.ok(proofValid(r.body, 'rest', '', n));
  assert.ok(!proofValid(r.body, 'ws', '', n));
  assert.equal((await rest(s, 'POST', '/v1/server-auth', { nonce: 'short' })).status, 400);
  assert.equal((await rest(s, 'POST', '/v1/server-auth', { nonce: n, extra: 1 })).status, 400);
  assert.equal((await rest(s, 'GET', '/v1/server-auth')).status, 400);
  await s.close();

  const plain = await startServer();
  assert.equal((await rest(plain, 'POST', '/v1/server-auth', { nonce: n })).status, 404);
  await plain.close();
});

test('socket: server_auth before hello gets server_proof for this room; then the normal handshake', async () => {
  const id = identity('eu-1');
  const s = await startServer({ serverIdentity: id });
  const room = await createRoom(s);
  const c = await TestClient.Join(s, room.session_id, room.join_token, { bNoHello: true });
  const challenge = c.Messages.find((m) => m.type === 'challenge')!;
  const n = nonce();
  c.Send('server_auth', { nonce: n });
  const proof = await c.Next('server_proof');
  assert.equal(proof.seq, challenge.seq, 'private: seq not advanced');
  assert.ok(proofValid(proof.payload, 'ws', room.session_id, n));
  assert.ok(!proofValid(proof.payload, 'ws', 'bbcdefghijklmnopqrstuv', n));
  // The ordinary hello still works on the same connection, with the server's challenge nonce.
  const me = new Identity();
  const nonceS = (challenge as { payload: { nonce: string } }).payload.nonce;
  c.Send('hello', { protocol: 1, join_token: room.join_token, public_key: me.PublicKey, signature: me.SignHello(room.session_id, nonceS), display_name: 'Verified guest' });
  await c.Next('welcome');
  await c.Next('state_snapshot');
  // After the handshake, server_auth is just a bad request: the socket stays open.
  const seq = c.Send('server_auth', { nonce: nonce() });
  const reply = await c.Reply(seq);
  assert.equal(reply.type, 'error');
  assert.equal(c.Closed, null);
  await teardown(s, [c]);
});

test('socket: only one server_auth per connection; a server without a key closes 4001 (as old servers do)', async () => {
  const s = await startServer({ serverIdentity: identity() });
  const room = await createRoom(s);
  const twice = await TestClient.Join(s, room.session_id, room.join_token, { bNoHello: true });
  twice.Send('server_auth', { nonce: nonce() });
  await twice.Next('server_proof');
  twice.Send('server_auth', { nonce: nonce() });
  assert.equal((await twice.WaitClosed()).code, 4001);
  await s.close();

  const plain = await startServer();
  const room2 = await createRoom(plain);
  const c = await TestClient.Join(plain, room2.session_id, room2.join_token, { bNoHello: true });
  c.Send('server_auth', { nonce: nonce() });
  assert.equal((await c.WaitClosed()).code, 4001);
  assert.ok(!c.Messages.some((m) => m.type === 'server_proof'));
  await plain.close();
});

test('old clients (hello straight after challenge) still join a server that has a key', async () => {
  const s = await startServer({ serverIdentity: identity() });
  const room = await createRoom(s);
  const c = await TestClient.Join(s, room.session_id, room.join_token, { displayName: 'Old build' });
  assert.ok(c.ParticipantId);
  await teardown(s, [c]);
});

test('certificates: proofs carry the front end certificate hashes from JAM_TLS_CERT_DIR', async () => {
  const dir = mkdtempSync(join(tmpdir(), 'jam-certs-'));
  try {
    const pki = makeDevPki(['127.0.0.1'], 7);
    writeFileSync(join(dir, 'site.crt'), pki.serverCert);
    const id = identity('eu-1', dir);
    const s = await startServer({ serverIdentity: id });
    const n = nonce();
    const r = await rest(s, 'POST', '/v1/server-auth', { nonce: n });
    assert.deepEqual(r.body.tls_cert_sha256, [createHash('sha256').update(new X509Certificate(pki.serverCert).raw).digest('hex')]);
    assert.ok(proofValid(r.body, 'rest', '', n));
    assert.ok(!proofValid({ ...r.body, tls_cert_sha256: [] }, 'rest', '', n), 'stripping the binding breaks the signature');
    await s.close();
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

test('configFromEnv: JAM_SERVER_KEY_FILE, JAM_SERVER_ID (default JAM_REGION), JAM_TLS_CERT_DIR', async () => {
  const { configFromEnv } = await import('../src/config.ts');
  const dir = mkdtempSync(join(tmpdir(), 'jam-key-'));
  const keys = ['JAM_SERVER_KEY_FILE', 'JAM_SERVER_ID', 'JAM_REGION', 'JAM_TLS_CERT_DIR'];
  const saved = Object.fromEntries(keys.map((k) => [k, process.env[k]]));
  try {
    const { privateKey, publicKey } = generateKeyPairSync('ed25519');
    const file = join(dir, 'current.pem');
    writeFileSync(file, privateKey.export({ type: 'pkcs8', format: 'pem' }) as string, { mode: 0o600 });
    process.env['JAM_SERVER_KEY_FILE'] = file;
    process.env['JAM_REGION'] = 'us-1';
    delete process.env['JAM_SERVER_ID'];
    const c = configFromEnv();
    assert.equal(c.serverIdentity?.ServerId, 'us-1');
    assert.equal(c.serverIdentity?.PublicKey, (publicKey.export({ format: 'jwk' }) as { x: string }).x);
    process.env['JAM_SERVER_ID'] = 'Bad Id';
    assert.throws(() => configFromEnv());
    process.env['JAM_SERVER_ID'] = 'eu-1';
    process.env['JAM_SERVER_KEY_FILE'] = join(dir, 'missing.pem');
    assert.throws(() => configFromEnv(), 'a configured but missing key fails startup');
    delete process.env['JAM_SERVER_KEY_FILE'];
    assert.equal(configFromEnv().serverIdentity, null);
  } finally {
    for (const k of keys) {
      if (saved[k] === undefined) delete process.env[k];
      else process.env[k] = saved[k];
    }
    rmSync(dir, { recursive: true, force: true });
  }
});
