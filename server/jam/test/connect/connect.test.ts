/**
 * Unrecorded Connect on the server (plan 10.10, ADR-0200 to ADR-0203): groups, presence events,
 * the blind relay, pairing with one-time codes, removal and retirement, limits, Origin rules and
 * the phone remote's headers. Real WebSocket clients and the remote's own crypto, no mocks.
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { generateKeyPairSync } from 'node:crypto';
import WebSocket from 'ws';
import { rest, startServer, eventually } from '../helpers.ts';
import { ConnectSocket, Device, Joiner, cc, inviterAnswer, pairCode, pairNewDevice } from './helpers.ts';
import { ServerIdentity, serverAuthSigningInput } from '../../src/identity/ServerIdentity.ts';
import { createPublicKey, verify } from 'node:crypto';
import { randomPairCode, PAIR_CODE_ALPHABET } from '../../src/util/crypto.ts';
import type { JamServer } from '../../src/server.ts';

async function done(server: JamServer, sockets: Array<ConnectSocket | null>): Promise<void> {
  for (const s of sockets) s?.Kill();
  await server.close();
  for (const s of sockets) s?.AssertClean();
  assert.equal(server.connect!.OutgoingViolations, 0);
}

test('devices of one group see each other come and go; other groups see nothing', async () => {
  const server = await startServer();
  const a = await Device.Create();
  const b = await Device.Create(a.Secret);
  const stranger = await Device.Create();
  const sa = await a.Join(server);
  const w = await sa.Next('welcome');
  assert.deepEqual(w.payload.devices, []);
  assert.equal(w.payload.device_id, await cc.deviceIdFor(a.Group.groupId, a.Key.publicKey), 'device ids are derivable on the device');
  const ss = await stranger.Join(server);
  const sb = await b.Join(server);
  assert.deepEqual((await sb.Next('welcome')).payload.devices, [a.DeviceId]);
  assert.equal((await sa.Next('device_online')).payload.device_id, b.DeviceId);
  sb.Send('leave', {});
  assert.equal((await sb.WaitClosed()).code, 1000);
  assert.deepEqual((await sa.Next('device_offline')).payload, { device_id: b.DeviceId, reason: 'left' });
  const sb2 = await b.Join(server);
  await sa.Next('device_online');
  sb2.Kill();
  assert.equal((await sa.Next('device_offline')).payload.reason, 'disconnected');
  assert.equal(ss.Count('device_online'), 0, 'the stranger is in another group');
  assert.equal(server.connect!.OnlineGroupCount(), 2);
  await done(server, [sa, ss]);
});

test('relay: sealed boxes reach one device or all, with the sender stamped by the server; the server only routes', async () => {
  const server = await startServer();
  const a = await Device.Create();
  const b = await Device.Create(a.Secret);
  const c = await Device.Create(a.Secret);
  const other = await Device.Create();
  const sockets = [await a.Join(server), await b.Join(server), await c.Join(server), await other.Join(server)];
  await a.SendBox('presence', { name: 'Desk' });
  const gotB = await b.NextBox('presence');
  const gotC = await c.NextBox('presence');
  assert.equal(gotB.from, a.DeviceId);
  assert.ok(gotB.toAll && gotC.toAll);
  assert.equal(gotB.body.name, 'Desk');
  await a.SendBox('command', { cmd_id: 'x1', action: 'pause' }, b.DeviceId);
  assert.equal((await b.NextBox('command')).body.action, 'pause');
  await new Promise((r) => setTimeout(r, 100));
  assert.ok(!c.Received.some((r) => r.kind === 'command'), 'a box to b is not delivered to c');
  assert.equal(other.Received.length, 0, 'never delivered to another group');
  // A box sealed for one recipient doesn't open as a broadcast or for another (AAD binds from and to).
  const box = await cc.seal(a.Group.boxKey, cc.boxAad(a.Group.groupId, a.DeviceId, b.DeviceId), 'x');
  await assert.rejects(cc.open(a.Group.boxKey, cc.boxAad(a.Group.groupId, a.DeviceId, c.DeviceId), box));
  await assert.rejects(cc.open(a.Group.boxKey, cc.boxAad(a.Group.groupId, b.DeviceId, b.DeviceId), box), 'a forged sender fails');
  // To a device that isn't online.
  const seq = a.Socket!.Send('relay', { to: other.DeviceId, box });
  const err = await a.Socket!.Next('error');
  assert.equal(err.payload.code, 'not_found');
  assert.equal(err.payload.re_seq, seq);
  await done(server, sockets);
});

test('handshake: bad signatures, wrong versions and stray frames close the socket; a nonce signs once', async () => {
  const server = await startServer();
  const d = await Device.Create();
  const s1 = await ConnectSocket.Open(server);
  s1.Send('hello', { connect: 1, group_token: d.Group.token, public_key: d.Key.publicKey, signature: await cc.signHello(d.Key.privateKey, 'not-the-nonce', d.Key.publicKey) });
  assert.equal((await s1.WaitClosed()).code, 4001);
  const s2 = await ConnectSocket.Open(server);
  s2.Send('hello', { connect: 2, group_token: d.Group.token, public_key: d.Key.publicKey, signature: await cc.signHello(d.Key.privateKey, s2.Challenge(), d.Key.publicKey) });
  assert.equal((await s2.Next('error')).payload.code, 'unsupported_protocol');
  assert.equal((await s2.WaitClosed()).code, 4001);
  const s3 = await ConnectSocket.Open(server);
  s3.Send('relay', { box: { n: 'AAAAAAAAAAAAAAAA', c: 'AAAAAAAAAAAAAAAAAAAAAA' } });
  assert.equal((await s3.WaitClosed()).code, 4001);
  const s4 = await ConnectSocket.Open(server);
  s4.SendRaw(Buffer.from([1, 2, 3]));
  assert.equal((await s4.WaitClosed()).code, 4002);
  // A Jam hello on the Connect path is not a Connect hello.
  const s5 = await ConnectSocket.Open(server);
  s5.SendRaw(JSON.stringify({ type: 'hello', seq: 1, ts: 1, payload: { protocol: 1, join_token: 'aaaaaaaaaaaaaaaaaaaaaa', public_key: d.Key.publicKey, signature: 'A'.repeat(86), display_name: 'x' } }));
  assert.equal((await s5.WaitClosed()).code, 4001);
  await done(server, [s1, s2, s3, s4, s5]);
});

test('pairing: code, committed key exchange, matching check codes, sealed grant; the new device joins the same group', async () => {
  const server = await startServer();
  const a = await Device.Create();
  const sa = await a.Join(server);
  const code = await pairCode(a);
  assert.match(code.code, /^[0-9ABCDEFGHJKMNPQRSTVWXYZ]{8}$/);
  assert.ok(code.expires_at_ms > Date.now() - 5000);
  const j = await Joiner.Start(server, code.code);
  assert.equal((await j.Socket.Next('pair_waiting')).payload.pair_id, code.pair_id);
  const answering = inviterAnswer(a);
  await j.Reveal('Pixel', 'phone');
  const ans = await answering;
  assert.equal(ans.sas, j.Sas, 'both screens show the same check code');
  assert.match(ans.sas, /^[0-9]{6}$/);
  assert.deepEqual(ans.info, { name: 'Pixel', type: 'phone' });
  const grant = await cc.seal(ans.key, cc.PAIR_GRANT_AAD, JSON.stringify({ group_secret: cc.b64url(a.Secret), name: 'Desk' }));
  sa.Send('pair_grant', { pair_id: ans.pairId, grant });
  const g = await j.Granted();
  assert.equal(g.group_secret, cc.b64url(a.Secret));
  assert.equal((await sa.Next('pair_ended')).payload.reason, 'completed');
  assert.equal((await j.Socket.WaitClosed()).code, 1000);
  const b = await Device.Create(cc.unb64url(g.group_secret));
  const sb = await b.Join(server);
  assert.deepEqual((await sb.Next('welcome')).payload.devices, [a.DeviceId]);
  await done(server, [sa, sb, j.Socket]);
});

test('pairing codes are single-use: the second redeem of a code is refused like a wrong code', async () => {
  const server = await startServer();
  const a = await Device.Create();
  const sa = await a.Join(server);
  const { code } = await pairCode(a);
  const j1 = await Joiner.Start(server, code);
  await j1.Socket.Next('pair_waiting');
  const j2 = await Joiner.Start(server, code);
  assert.equal((await j2.Socket.Next('error')).payload.code, 'not_found');
  assert.equal((await j2.Socket.WaitClosed()).code, 4004);
  assert.equal(server.connect!.ActiveCodeCount(), 0);
  // A code nobody issued.
  const j3 = await Joiner.Start(server, 'ABCDEFGH');
  assert.equal((await j3.Socket.WaitClosed()).code, 4004);
  await done(server, [sa, j1.Socket, j2.Socket, j3.Socket]);
});

test('pairing: codes expire, a decline ends it for both, and either side leaving ends it', async () => {
  const server = await startServer({ connectPairCodeTtlMs: 200, connectPairStartBucket: [10, 10] });
  const a = await Device.Create();
  const sa = await a.Join(server);
  const first = await pairCode(a);
  assert.deepEqual((await sa.Next('pair_ended')).payload, { pair_id: first.pair_id, reason: 'expired' });
  const late = await Joiner.Start(server, first.code);
  assert.equal((await late.Socket.WaitClosed()).code, 4004);
  // Decline.
  const second = await pairCode(a);
  const j = await Joiner.Start(server, second.code);
  await sa.Next('pair_request');
  sa.Send('pair_cancel', { pair_id: second.pair_id });
  assert.equal((await j.Socket.Next('pair_ended')).payload.reason, 'declined');
  assert.equal((await j.Socket.WaitClosed()).code, 1000);
  // The new device gives up.
  const third = await pairCode(a);
  const j2 = await Joiner.Start(server, third.code);
  await sa.Next('pair_request');
  j2.Socket.Kill();
  assert.equal((await sa.Next('pair_ended', (p) => p.pair_id === third.pair_id)).payload.reason, 'peer_left');
  // A new code replaces the old one.
  const fourth = await pairCode(a);
  const fifth = await pairCode(a);
  const replaced = sa.Messages.find((m) => m.type === 'pair_ended' && m.payload.pair_id === fourth.pair_id);
  assert.ok(replaced && replaced.type === 'pair_ended' && replaced.payload.reason === 'replaced');
  assert.notEqual(fourth.code, fifth.code);
  // Steps out of order are refused.
  sa.Send('pair_key', { pair_id: fifth.pair_id, public_key: (await cc.newPairKey()).publicKey });
  assert.equal((await sa.Next('error')).payload.code, 'not_found');
  await done(server, [sa, late.Socket, j.Socket, j2.Socket]);
});

test('pairing brute force: per-IP and server-wide limits on typed codes', async () => {
  const server = await startServer({ connectPairHelloBucket: [3, 0.01], connectPairGlobalBucket: [100, 1] });
  const sockets: ConnectSocket[] = [];
  for (let i = 0; i < 3; i++) {
    const j = await Joiner.Start(server, randomPairCode());
    sockets.push(j.Socket);
    assert.equal((await j.Socket.WaitClosed()).code, 4004);
  }
  const blocked = await Joiner.Start(server, randomPairCode());
  sockets.push(blocked.Socket);
  const e = await blocked.Socket.Next('error');
  assert.equal(e.payload.code, 'rate_limited');
  assert.ok((e.payload.retry_after_ms ?? 0) > 1000);
  assert.equal((await blocked.Socket.WaitClosed()).code, 4001);
  await done(server, sockets);

  const server2 = await startServer({ connectPairHelloBucket: [100, 100], connectPairGlobalBucket: [2, 0.01] });
  const s2: ConnectSocket[] = [];
  for (let i = 0; i < 2; i++) s2.push((await Joiner.Start(server2, randomPairCode())).Socket);
  const g = await Joiner.Start(server2, randomPairCode());
  s2.push(g.Socket);
  assert.equal((await g.Socket.Next('error')).payload.code, 'rate_limited');
  await done(server2, s2);
});

test('pairing math: a substituted key changes the check code, and a revealed key must match its commitment', async () => {
  const inviter = await cc.newPairKey();
  const joiner = await cc.newPairKey();
  const mallory = await cc.newPairKey();
  const nonce = cc.randomBytes(16);
  const honest = await cc.pairSecrets(await cc.sharedSecret(joiner.privateKey, inviter.publicKey), 'pairpairpairpairpairpa', inviter.publicRaw, joiner.publicRaw, nonce);
  const same = await cc.pairSecrets(await cc.sharedSecret(inviter.privateKey, joiner.publicKey), 'pairpairpairpairpairpa', inviter.publicRaw, joiner.publicRaw, nonce);
  assert.equal(honest.sas, same.sas);
  // A relay in the middle talks to each side with its own key: the two codes no longer agree.
  const toJoiner = await cc.pairSecrets(await cc.sharedSecret(joiner.privateKey, mallory.publicKey), 'pairpairpairpairpairpa', mallory.publicRaw, joiner.publicRaw, nonce);
  const toInviter = await cc.pairSecrets(await cc.sharedSecret(inviter.privateKey, mallory.publicKey), 'pairpairpairpairpairpa', inviter.publicRaw, mallory.publicRaw, nonce);
  assert.notEqual(toJoiner.sas, toInviter.sas);
  assert.notEqual(await cc.commitment(mallory.publicRaw, nonce), await cc.commitment(joiner.publicRaw, nonce));
  // A low-order (all-zero) peer key is refused.
  await assert.rejects(cc.sharedSecret(inviter.privateKey, cc.b64url(new Uint8Array(32))));
  assert.equal(cc.normaliseCode('abcd-efgh'), 'ABCDEFGH');
  assert.equal(cc.normaliseCode('0OIL 1234'), '00111234');
  assert.equal(cc.normaliseCode('ABCU1234'), null, 'U is not in the alphabet');
  assert.equal(PAIR_CODE_ALPHABET.length, 32);
});

test('remove_device: the removed device is cut off and refused; retire ends the old group for everyone', async () => {
  const server = await startServer();
  const a = await Device.Create();
  const b = await Device.Create(a.Secret);
  const c = await Device.Create(a.Secret);
  const sa = await a.Join(server);
  const sb = await b.Join(server);
  const sc = await c.Join(server);
  const seq = sa.Send('remove_device', { device_id: c.DeviceId });
  assert.equal((await sa.Next('ack')).payload.re_seq, seq);
  assert.equal((await sc.WaitClosed()).code, 4003);
  assert.deepEqual((await sb.Next('device_offline', (p) => p.device_id === c.DeviceId)).payload.reason, 'removed');
  const again = await c.Join(server);
  assert.equal((await again.WaitClosed()).code, 4003);
  // Rekey: a moves b to a new secret (sealed box, to b only), then retires the old group.
  const next = cc.newGroupSecret();
  await a.SendBox('rekey', { group_secret: cc.b64url(next) }, b.DeviceId);
  assert.equal((await b.NextBox('rekey')).body.group_secret, cc.b64url(next));
  sa.Send('retire', {});
  assert.equal((await sb.WaitClosed()).code, 4006);
  assert.equal((await sa.WaitClosed()).code, 4006);
  const old = await c.Join(server);
  assert.equal((await old.Next('error')).payload.code, 'group_retired');
  assert.equal((await old.WaitClosed()).code, 4006);
  const a2 = await Device.Create(next);
  const b2 = await Device.Create(next);
  const sa2 = await a2.Join(server);
  const sb2 = await b2.Join(server);
  assert.deepEqual((await sb2.Next('welcome')).payload.devices, [a2.DeviceId]);
  await done(server, [sa2, sb2, again, old]);
});

test('the same device key again replaces the older socket; groups are capped', async () => {
  const server = await startServer({ connectMaxDevices: 2 });
  const a = await Device.Create();
  const b = await Device.Create(a.Secret);
  const sa = await a.Join(server);
  const sb = await b.Join(server);
  const sa2 = await a.Join(server);
  assert.equal((await sa.WaitClosed()).code, 4005);
  await sa2.Next('welcome');
  await new Promise((r) => setTimeout(r, 50));
  assert.equal(sb.Count('device_offline'), 0, 'a replacement is not a departure');
  const c = await Device.Create(a.Secret);
  const sc = await c.Join(server);
  assert.equal((await sc.Next('error')).payload.code, 'group_full');
  assert.equal((await sc.WaitClosed()).code, 4007);
  await done(server, [sa2, sb, sc]);
});

test('relays are rate limited per socket; frames over the cap close the socket', async () => {
  const server = await startServer({ connectRelayBucket: [3, 0.01], connectMaxMessageBytes: 4096 });
  const a = await Device.Create();
  const b = await Device.Create(a.Secret);
  const sa = await a.Join(server);
  const sb = await b.Join(server);
  for (let i = 0; i < 4; i++) await a.SendBox('presence', { i });
  assert.equal((await sa.Next('error')).payload.code, 'rate_limited');
  await eventually(() => b.Received.length === 3, 2000, 'three delivered');
  sa.SendRaw(JSON.stringify({ type: 'relay', seq: 9, ts: 1, payload: { box: { n: 'AAAAAAAAAAAAAAAA', c: 'A'.repeat(8000) } } }));
  assert.equal((await sa.WaitClosed()).code, 1009);
  await done(server, [sb]);
});

test('server identity: the Connect socket proves the key with context "connect"', async () => {
  const { privateKey } = generateKeyPairSync('ed25519');
  const server = await startServer({ serverIdentity: new ServerIdentity(privateKey, 'eu-1') });
  const s = await ConnectSocket.Open(server);
  const nonce = cc.b64url(cc.randomBytes(32));
  s.Send('server_auth', { nonce });
  const p = (await s.Next('server_proof')).payload;
  const key = createPublicKey({ key: { kty: 'OKP', crv: 'Ed25519', x: p.public_key }, format: 'jwk' });
  assert.ok(verify(null, serverAuthSigningInput('connect', 'eu-1', '', nonce, p.tls_cert_sha256), key, Buffer.from(p.signature, 'base64url')));
  assert.ok(!verify(null, serverAuthSigningInput('ws', 'eu-1', '', nonce, p.tls_cert_sha256), key, Buffer.from(p.signature, 'base64url')), 'not a room proof');
  s.Send('server_auth', { nonce });
  assert.equal((await s.WaitClosed()).code, 4001, 'once per socket');
  await done(server, [s]);
});

test('Origin: other sites are refused; the remote\'s own origin and native clients pass', async () => {
  const server = await startServer();
  const refused = await new Promise<number>((resolve) => {
    const ws = new WebSocket(`ws://127.0.0.1:${server.port}/v1/connect/ws`, { headers: { Origin: 'https://evil.example' } });
    ws.on('unexpected-response', (_r, res) => resolve(res.statusCode ?? 0));
    ws.on('error', () => undefined);
  });
  assert.equal(refused, 403);
  const own = await ConnectSocket.Open(server, { Origin: `http://127.0.0.1:${server.port}` });
  const native = await ConnectSocket.Open(server);
  // The Jam's own paths keep their strict rule: the remote's origin isn't allowlisted there.
  const r = await rest(server, 'POST', '/v1/rooms', {}, { Origin: `http://127.0.0.1:${server.port}` });
  assert.equal(r.status, 403);
  await done(server, [own, native]);
  const pinned = await startServer({ connectWebOrigin: 'https://52.19.60.1' });
  const ok = await ConnectSocket.Open(pinned, { Origin: 'https://52.19.60.1' });
  const hostBased = await new Promise<number>((resolve) => {
    const ws = new WebSocket(`ws://127.0.0.1:${pinned.port}/v1/connect/ws`, { headers: { Origin: `http://127.0.0.1:${pinned.port}` } });
    ws.on('unexpected-response', (_r, res) => resolve(res.statusCode ?? 0));
    ws.on('error', () => undefined);
  });
  assert.equal(hostBased, 403, 'with JAM_CONNECT_ORIGIN set, only that origin');
  await done(pinned, [ok]);
});

test('the phone remote: a fixed file list with a strict policy, GET and HEAD only', async () => {
  const server = await startServer();
  const page = await rest(server, 'GET', '/connect/');
  assert.equal(page.status, 200);
  assert.match(String(page.body), /<script type="module" src="app\.js"><\/script>/);
  const csp = page.headers.get('content-security-policy') ?? '';
  assert.match(csp, /default-src 'none'/);
  assert.match(csp, /script-src 'self'(;|$)/);
  assert.ok(!/unsafe-inline|unsafe-eval|\*;/.test(csp));
  assert.match(csp, /frame-ancestors 'none'/);
  assert.equal(page.headers.get('x-frame-options'), 'DENY');
  assert.equal(page.headers.get('referrer-policy'), 'no-referrer');
  assert.equal(page.headers.get('x-content-type-options'), 'nosniff');
  for (const f of ['app.js', 'connect-crypto.js', 'app.css', 'manifest.webmanifest', 'icon.svg']) {
    const r = await rest(server, 'GET', `/connect/${f}`);
    assert.equal(r.status, 200, f);
    assert.ok(r.headers.get('content-security-policy'), f);
  }
  assert.equal((await rest(server, 'GET', '/connect/../src/config.ts')).status, 404);
  assert.equal((await rest(server, 'GET', '/connect/secret.js')).status, 404);
  assert.equal((await rest(server, 'POST', '/connect/', {})).status, 405);
  const moved = await rest(server, 'GET', '/connect');
  assert.equal(moved.status, 301);
  assert.equal(moved.headers.get('location'), '/connect/');
  const etag = page.headers.get('etag')!;
  assert.equal((await rest(server, 'GET', '/connect/', undefined, { 'If-None-Match': etag })).status, 304);
  await server.close();
});

test('Connect off: no socket path, no remote', async () => {
  const server = await startServer({ connectEnabled: false });
  assert.equal(server.connect, null);
  await assert.rejects(ConnectSocket.Open(server), /404/);
  assert.equal((await rest(server, 'GET', '/connect/')).status, 404);
  await server.close();
});

test('end to end with the helpers: pairNewDevice yields a working second device', async () => {
  const server = await startServer();
  const a = await Device.Create();
  const sa = await a.Join(server);
  const b = await pairNewDevice(server, a);
  await b.SendBox('presence', { name: 'Phone' });
  assert.equal((await a.NextBox('presence')).from, b.DeviceId);
  await done(server, [sa, b.Socket]);
});
