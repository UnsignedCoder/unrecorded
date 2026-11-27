/**
 * M11-26 (ADR-0176): Redis and Sentinel TLS. Configuration validation (every refusal happens at
 * startup), the dial options (verification on, SNI and name checks), the dev PKI generator, and
 * real TLS handshakes of our RESP client against a node:tls listener holding the generated
 * certificates. The same client against a real TLS Redis is test/split/redis-tls.test.ts.
 */
import { test, after } from 'node:test';
import assert from 'node:assert/strict';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { createPrivateKey, X509Certificate } from 'node:crypto';
import { createServer, type TLSSocket } from 'node:tls';
import type { AddressInfo } from 'node:net';
import { RedisConnection, redisOptionsFromEnv, redisTlsFromEnv, tlsDialOptions, type RedisTlsOptions } from '../../src/redis/RedisClient.ts';
import { RespParser } from '../../src/redis/Resp.ts';
import { makeDevPki, writeDevPki, devPkiIsCurrent, DEV_SERVER_NAMES } from '../../deploy/make-tls.ts';

const dir = mkdtempSync(join(tmpdir(), 'jam-tls-'));
after(() => rmSync(dir, { recursive: true, force: true }));
const pki = makeDevPki(['localhost', '127.0.0.1']);
const files = writeDevPki(join(dir, 'good'), pki);
const other = writeDevPki(join(dir, 'other'), makeDevPki(['localhost', '127.0.0.1']));
const notPem = join(dir, 'not.pem');
writeFileSync(notPem, 'hello');

async function refuses(env: NodeJS.ProcessEnv, pattern: RegExp): Promise<void> {
  await assert.rejects(redisOptionsFromEnv('t', env), pattern);
}

test('M11-26 config: plain TCP by default outside production; TLS by default in production, with AUTH required', async () => {
  const dev = await redisOptionsFromEnv('t', {});
  assert.equal(dev.tls, undefined, 'local runs and unit tests keep plain TCP');
  const prod = await redisOptionsFromEnv('t', { NODE_ENV: 'production', JAM_REDIS_PASSWORD: 'pw' });
  assert.ok(prod.tls, 'production encrypts unless told otherwise');
  assert.notEqual(prod.tls.bInsecureSkipVerify, true);
  await refuses({ NODE_ENV: 'production' }, /JAM_REDIS_PASSWORD .* required/);
  const off = await redisOptionsFromEnv('t', { NODE_ENV: 'production', JAM_REDIS_PASSWORD: 'pw', JAM_REDIS_TLS: '0' });
  assert.equal(off.tls, undefined, 'an explicit opt-out on one host stays possible');
  await refuses({ JAM_REDIS_TLS: 'yes' }, /must be 0 or 1/);
  await refuses({ JAM_REDIS_TLS_CA_FILE: files.ca }, /set but JAM_REDIS_TLS is off/);
});

test('M11-26 config: certificate checks can only be skipped by a dev flag, which production refuses', async () => {
  await refuses({ NODE_ENV: 'production', JAM_REDIS_PASSWORD: 'pw', JAM_REDIS_TLS: '1', JAM_REDIS_TLS_INSECURE_SKIP_VERIFY: '1' }, /development only/);
  await refuses({ JAM_REDIS_TLS_INSECURE_SKIP_VERIFY: '1' }, /needs JAM_REDIS_TLS=1/);
  const dev = await redisOptionsFromEnv('t', { JAM_REDIS_TLS: '1', JAM_REDIS_TLS_INSECURE_SKIP_VERIFY: '1' });
  assert.equal(dev.tls?.bInsecureSkipVerify, true);
  assert.equal(tlsDialOptions({ host: 'redis', port: 6379 }, dev.tls!).rejectUnauthorized, false);
  const strict = await redisOptionsFromEnv('t', { JAM_REDIS_TLS: '1' });
  assert.equal(tlsDialOptions({ host: 'redis', port: 6379 }, strict.tls!).rejectUnauthorized, true);
});

test('M11-26 config: files are read and checked at startup (PEM, CA parses, cert with its own key)', async () => {
  const ok = await redisOptionsFromEnv('t', { JAM_REDIS_TLS: '1', JAM_REDIS_TLS_CA_FILE: files.ca, JAM_REDIS_TLS_CERT_FILE: files.clientCert, JAM_REDIS_TLS_KEY_FILE: files.clientKey });
  assert.equal(ok.tls?.ca, pki.ca);
  assert.equal(ok.tls?.cert, pki.clientCert);
  await refuses({ JAM_REDIS_TLS: '1', JAM_REDIS_TLS_CA_FILE: join(dir, 'missing.crt') }, /cannot read/);
  await refuses({ JAM_REDIS_TLS: '1', JAM_REDIS_TLS_CA_FILE: notPem }, /is not PEM/);
  await refuses({ JAM_REDIS_TLS: '1', JAM_REDIS_TLS_CA_FILE: files.clientKey }, /no readable certificate/);
  await refuses({ JAM_REDIS_TLS: '1', JAM_REDIS_TLS_CERT_FILE: files.clientCert }, /go together/);
  await refuses({ JAM_REDIS_TLS: '1', JAM_REDIS_TLS_CERT_FILE: files.clientCert, JAM_REDIS_TLS_KEY_FILE: other.clientKey }, /rejected/);
});

test('M11-26 config: Sentinels follow JAM_REDIS_TLS unless told otherwise; names are DNS names', async () => {
  const base = { JAM_REDIS_TLS: '1', JAM_REDIS_TLS_CA_FILE: files.ca, JAM_REDIS_SENTINELS: 's1:26379,s2:26379' };
  const both = await redisOptionsFromEnv('t', base);
  assert.ok(both.tls && both.sentinelTls);
  assert.equal(both.sentinelTls.ca, pki.ca, 'same CA for the Sentinels');
  const plainSentinels = await redisOptionsFromEnv('t', { ...base, JAM_REDIS_SENTINEL_TLS: '0' });
  assert.ok(plainSentinels.tls && !plainSentinels.sentinelTls);
  const named = await redisOptionsFromEnv('t', { ...base, JAM_REDIS_TLS_SERVERNAME: 'redis.internal', JAM_REDIS_SENTINEL_TLS_SERVERNAME: 'sentinel.internal' });
  assert.equal(named.tls?.servername, 'redis.internal');
  assert.equal(named.sentinelTls?.servername, 'sentinel.internal');
  await refuses({ ...base, JAM_REDIS_TLS_SERVERNAME: 'redis:6379' }, /DNS name/);
  await refuses({ ...base, JAM_REDIS_TLS_SERVERNAME: 'https://redis' }, /DNS name/);
  const noSentinels = await redisOptionsFromEnv('t', { JAM_REDIS_TLS: '1' });
  assert.equal(noSentinels.sentinelTls, undefined);
});

test('M11-26 dial options: TLS 1.2+, SNI and name check for DNS names, IP SANs for addresses', async () => {
  const t = (await redisTlsFromEnv({ JAM_REDIS_TLS: '1', JAM_REDIS_TLS_CA_FILE: files.ca })).tls!;
  const byName = tlsDialOptions({ host: 'redis-primary', port: 6379 }, t);
  assert.equal(byName.servername, 'redis-primary');
  assert.equal(byName.minVersion, 'TLSv1.2');
  assert.equal(byName.rejectUnauthorized, true);
  const byIp = tlsDialOptions({ host: '172.30.99.10', port: 6379 }, t);
  assert.equal(byIp.servername, undefined, 'no SNI for an address; node checks the IP SANs');
  assert.equal(tlsDialOptions({ host: '172.30.99.10', port: 6379 }, { ...t, servername: 'redis-primary' }).servername, 'redis-primary');
});

test('M11-26 dev PKI: a CA, a server certificate for every node, a client certificate; renewed when missing', () => {
  const p = makeDevPki();
  const ca = new X509Certificate(p.ca);
  const server = new X509Certificate(p.serverCert);
  const client = new X509Certificate(p.clientCert);
  assert.ok(ca.ca && !server.ca && !client.ca);
  assert.ok(server.verify(ca.publicKey) && client.verify(ca.publicKey));
  assert.ok(!server.verify(new X509Certificate(makeDevPki().ca).publicKey), 'each run is its own CA');
  for (const n of DEV_SERVER_NAMES) assert.ok(/^\d/.test(n) ? server.checkIP(n) : server.checkHost(n), n);
  assert.equal(server.checkHost('evil.example'), undefined);
  assert.ok(server.checkPrivateKey(createPrivateKey(p.serverKey)) && client.checkPrivateKey(createPrivateKey(p.clientKey)));
  // The only private keys written are the two leaves': nobody can mint more certificates.
  assert.deepEqual(Object.keys(p).sort(), ['ca', 'clientCert', 'clientKey', 'serverCert', 'serverKey']);
  assert.ok(!ca.checkPrivateKey(createPrivateKey(p.serverKey)) && !ca.checkPrivateKey(createPrivateKey(p.clientKey)));
  assert.ok(!p.ca.includes('PRIVATE KEY'));
  assert.ok(devPkiIsCurrent(join(dir, 'good')));
  assert.ok(!devPkiIsCurrent(join(dir, 'nothing-here')));
});

/** A TLS listener that answers every RESP command with +OK (PING with +PONG). */
async function tlsListener(opts: { requestCert: boolean }): Promise<{ port: number; close: () => Promise<void>; authorized: boolean[] }> {
  const authorized: boolean[] = [];
  const server = createServer({ cert: pki.serverCert, key: pki.serverKey, ca: pki.ca, requestCert: opts.requestCert, rejectUnauthorized: opts.requestCert, minVersion: 'TLSv1.2' }, (s: TLSSocket) => {
    authorized.push(s.authorized);
    const parser = new RespParser();
    s.on('data', (chunk: Buffer) => {
      for (const cmd of parser.Feed(chunk)) s.write(Array.isArray(cmd) && cmd[0] === 'PING' ? '+PONG\r\n' : '+OK\r\n');
    });
    s.on('error', () => undefined);
  });
  server.on('tlsClientError', () => undefined);
  await new Promise<void>((r) => server.listen(0, '127.0.0.1', () => r()));
  const port = (server.address() as AddressInfo).port;
  return { port, authorized, close: () => new Promise<void>((r) => server.close(() => r())) };
}

async function tryConnect(port: number, tls: RedisTlsOptions, host = '127.0.0.1'): Promise<boolean> {
  const c = new RedisConnection({ host, port, name: 'tls-test', password: 'pw', connectTimeoutMs: 1000, commandTimeoutMs: 1000, tls });
  try {
    await c.Open(1500);
    return (await c.Command(['PING'])) === 'PONG';
  } catch {
    return false;
  } finally {
    c.Close();
  }
}

test('M11-26 handshake: mTLS with the right CA connects; wrong CA, missing client cert, wrong name and plain TCP do not', async () => {
  const mtls = await tlsListener({ requestCert: true });
  try {
    const good: RedisTlsOptions = { ca: pki.ca, cert: pki.clientCert, key: pki.clientKey };
    assert.ok(await tryConnect(mtls.port, good), 'verified both ways');
    assert.ok(await tryConnect(mtls.port, good, 'localhost'), 'by DNS name too (SNI + name check)');
    assert.ok(!(await tryConnect(mtls.port, { ...good, ca: makeDevPki().ca })), 'a server certificate from another CA is refused');
    assert.ok(!(await tryConnect(mtls.port, { ca: pki.ca })), 'the server demands a client certificate');
    assert.ok(!(await tryConnect(mtls.port, { ...good, servername: 'not-in-the-cert.example' })), 'a name the certificate lacks is refused');
    assert.ok(!(await tryConnect(mtls.port, { ...good, ca: undefined as unknown as string })), 'Node\'s public roots don\'t vouch for a private CA');
    const plain = new RedisConnection({ host: '127.0.0.1', port: mtls.port, name: 'plain', connectTimeoutMs: 500, commandTimeoutMs: 500 });
    await assert.rejects(plain.Open(1000), 'plain TCP never gets a RESP session from a TLS port');
    plain.Close();
    assert.ok(mtls.authorized.every((a) => a), 'every session the server accepted had a verified client');
  } finally {
    await mtls.close();
  }
  const serverOnly = await tlsListener({ requestCert: false });
  try {
    assert.ok(await tryConnect(serverOnly.port, { ca: pki.ca }), 'server-only TLS (no client certificate) when the server allows it');
    assert.ok(await tryConnect(serverOnly.port, { ca: makeDevPki().ca, bInsecureSkipVerify: true }), 'the dev flag really skips verification (and production refuses it)');
  } finally {
    await serverOnly.close();
  }
});
