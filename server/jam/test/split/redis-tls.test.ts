/**
 * M11-26 (ADR-0176) against a real Redis that listens only on TLS and demands a client certificate
 * (`npm run test:split` starts it with a fresh dev PKI): our RESP client verifies the server,
 * presents its certificate, is refused on every misconfiguration, and the split deployment (two
 * orchestrators, two gateways) runs a room over it. Skipped without JAM_TEST_REDIS_TLS.
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { TEST_CONFIG, roomWith } from '../helpers.ts';
import { startSplit } from './topology.ts';
import { RedisConnection, type RedisOptions, type RedisTlsOptions } from '../../src/redis/RedisClient.ts';
import { makeDevPki, TLS_FILES } from '../../deploy/make-tls.ts';

const hp = process.env['JAM_TEST_REDIS_TLS'];
const dir = process.env['JAM_TEST_REDIS_TLS_DIR'];
const SKIP = { skip: hp && dir ? false : 'needs JAM_TEST_REDIS_TLS (npm run test:split)' };
const pem = (f: keyof typeof TLS_FILES): string => readFileSync(join(dir!, TLS_FILES[f]), 'utf8');

function options(tls: RedisTlsOptions | undefined, name = 'tls-it'): RedisOptions {
  const i = hp!.lastIndexOf(':');
  const o: RedisOptions = { host: hp!.slice(0, i), port: Number(hp!.slice(i + 1)), name, commandTimeoutMs: 1000, connectTimeoutMs: 1500 };
  const pw = process.env['JAM_TEST_REDIS_TLS_PASSWORD'];
  if (pw) o.password = pw;
  if (tls) o.tls = tls;
  return o;
}

const good = (): RedisTlsOptions => ({ ca: pem('ca'), cert: pem('clientCert'), key: pem('clientKey') });

async function opens(o: RedisOptions): Promise<boolean> {
  const c = new RedisConnection(o);
  try {
    await c.Open(2000);
    return (await c.Command(['PING'])) === 'PONG';
  } catch {
    return false;
  } finally {
    c.Close();
  }
}

test('M11-26: our client speaks mutual TLS to a real Redis and round-trips data', SKIP, async () => {
  const c = new RedisConnection(options(good()));
  await c.Open(3000);
  try {
    assert.equal(await c.Command(['SET', 'jam:tls-test', 'é over TLS']), 'OK');
    assert.equal(await c.Command(['GET', 'jam:tls-test']), 'é over TLS');
    const r = await c.Transaction([['INCR', 'jam:tls-n'], ['INCR', 'jam:tls-n']]);
    assert.deepEqual(r, [1, 2]);
  } finally {
    c.Close();
  }
});

test('M11-26: a real TLS Redis refuses plain TCP, a missing client certificate, a foreign CA and a wrong name', SKIP, async () => {
  assert.ok(!(await opens(options(undefined, 'plain'))), 'plain TCP to the TLS port');
  assert.ok(!(await opens(options({ ca: pem('ca') }, 'no-client-cert'))), 'Redis demands a client certificate');
  const foreign = makeDevPki(['localhost', '127.0.0.1']);
  assert.ok(!(await opens(options({ ...good(), ca: foreign.ca }, 'foreign-ca'))), 'a server certificate our CA did not issue');
  assert.ok(!(await opens(options({ ca: pem('ca'), cert: foreign.clientCert, key: foreign.clientKey }, 'foreign-client'))), 'a client certificate Redis did not issue');
  assert.ok(!(await opens(options({ ...good(), servername: 'not-in-the-cert.example' }, 'wrong-name'))), 'a name the certificate lacks');
  assert.ok(await opens(options({ ...good(), servername: 'localhost' }, 'right-name')), 'and the right name passes');
});

test('M11-26: the split deployment (2 orchestrators, 2 gateways) runs a room over TLS Redis', SKIP, async () => {
  const s = await startSplit({ ...TEST_CONFIG }, options(good(), 'split-tls'));
  try {
    const { host, guests } = await roomWith(s, 1);
    const seq = guests[0]!.Send('chat', { text: 'over TLS' });
    assert.equal((await guests[0]!.Reply(seq, 5000)).type, 'ack');
    await host.Saw('chat_message', (p) => p.message.text === 'over TLS', 5000);
    for (const c of [host, ...guests]) c.Kill();
    for (const c of [host, ...guests]) c.AssertClean();
  } finally {
    await s.close();
  }
});
