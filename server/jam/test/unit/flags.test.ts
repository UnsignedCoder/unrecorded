/**
 * Kill switches and 0/1 environment switches (code review batch 4): one strict parser, "1" on and
 * "0" off; an unknown value fails startup (environment) or counts as off (runtime source); a
 * source that is down is asked once per cache time, and concurrent checks share one read.
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { Flags, parseFlag, type FlagSource } from '../../src/flags/Flags.ts';
import { configFromEnv } from '../../src/config.ts';

test('parseFlag: 1 and 0 only, unset is empty or missing, everything else is invalid', () => {
  assert.equal(parseFlag('1'), 'on');
  assert.equal(parseFlag('0'), 'off');
  assert.equal(parseFlag(undefined), 'unset');
  assert.equal(parseFlag(''), 'unset');
  for (const v of ['true', 'false', 'yes', 'no', 'on', 'off', ' 1', '1 ', '01', '2', 'TRUE']) assert.equal(parseFlag(v), 'invalid', v);
});

test('flags: a value that is not 1 or 0 in the runtime source counts as off, an empty one as unset', async () => {
  let values: Record<string, string> = {};
  const f = new Flags('eu-1', { jamEnabled: true, regionEnabled: true }, { Read: async () => values }, 0);
  values = { jam_enabled: 'true' };
  assert.deepEqual(await f.Check(), { ok: false, flag: 'jam_enabled' }, 'never turns the Jam on by accident');
  values = { jam_enabled: '1', 'jam_region_enabled:eu-1': 'on' };
  assert.deepEqual(await f.Check(), { ok: false, flag: 'jam_region_enabled' });
  values = { jam_enabled: '' };
  assert.deepEqual(await f.Check(), { ok: true }, 'empty falls back to the default, as in the environment');
});

test('flags: a failed read is cached for the cache time, not retried on every check', async () => {
  let reads = 0;
  let bBroken = false;
  const source: FlagSource = {
    Read: async () => {
      reads++;
      if (bBroken) throw new Error('redis down');
      return { jam_enabled: '0' };
    },
  };
  const f = new Flags('eu-1', { jamEnabled: true, regionEnabled: true }, source, 40);
  assert.deepEqual(await f.Check(), { ok: false, flag: 'jam_enabled' });
  assert.equal(reads, 1);
  await new Promise((r) => setTimeout(r, 60));
  bBroken = true;
  for (let i = 0; i < 20; i++) assert.deepEqual(await f.Check(), { ok: false, flag: 'jam_enabled' }, 'last known value stays');
  assert.equal(reads, 2, 'one failed read, then the failure is cached');
  await new Promise((r) => setTimeout(r, 60));
  await f.Check();
  assert.equal(reads, 3, 'asked again once the cache time is over');
});

test('flags: concurrent checks share one read (single flight), also when the read fails', async () => {
  let reads = 0;
  let release: (v: Record<string, string>) => void = () => undefined;
  let fail: (e: Error) => void = () => undefined;
  const source: FlagSource = {
    Read: () => {
      reads++;
      return new Promise((resolve, reject) => {
        release = resolve;
        fail = reject;
      });
    },
  };
  const f = new Flags('eu-1', { jamEnabled: true, regionEnabled: true }, source, 0);
  const checks = Array.from({ length: 50 }, () => f.Check());
  await new Promise((r) => setImmediate(r));
  assert.equal(reads, 1);
  release({ 'jam_region_enabled:eu-1': '0' });
  for (const v of await Promise.all(checks)) assert.deepEqual(v, { ok: false, flag: 'jam_region_enabled' });

  await new Promise((r) => setTimeout(r, 2));
  const failing = Array.from({ length: 50 }, () => f.Check());
  await new Promise((r) => setImmediate(r));
  assert.equal(reads, 2);
  fail(new Error('timeout'));
  for (const v of await Promise.all(failing)) assert.deepEqual(v, { ok: false, flag: 'jam_region_enabled' }, 'last known values');
});

test('flags: a source that throws synchronously never pins the in-flight read', async () => {
  let reads = 0;
  const source = {
    Read: (): Promise<Record<string, string>> => {
      reads++;
      throw new Error('sync throw');
    },
  };
  const f = new Flags('eu-1', { jamEnabled: true, regionEnabled: true }, source, 0);
  assert.deepEqual(await f.Check(), { ok: true });
  await new Promise((r) => setTimeout(r, 2));
  await f.Check();
  assert.equal(reads, 2, 'the next check after the cache time reads again');
});

test('configFromEnv: 0/1 switches are strict; anything else fails startup, as documented', () => {
  const names = ['JAM_ENABLED', 'JAM_REGION_ENABLED', 'JAM_CONNECT_ENABLED', 'JAM_TRUST_PROXY'];
  const saved = Object.fromEntries(names.map((k) => [k, process.env[k]]));
  try {
    for (const k of names) delete process.env[k];
    let c = configFromEnv();
    assert.deepEqual([c.jamEnabled, c.jamRegionEnabled, c.connectEnabled, c.trustProxy], [true, true, true, false], 'defaults');
    for (const k of names) process.env[k] = '';
    c = configFromEnv();
    assert.deepEqual([c.jamEnabled, c.jamRegionEnabled, c.connectEnabled, c.trustProxy], [true, true, true, false], 'empty is the default');
    process.env['JAM_ENABLED'] = '0';
    process.env['JAM_REGION_ENABLED'] = '0';
    process.env['JAM_CONNECT_ENABLED'] = '0';
    process.env['JAM_TRUST_PROXY'] = '1';
    c = configFromEnv();
    assert.deepEqual([c.jamEnabled, c.jamRegionEnabled, c.connectEnabled, c.trustProxy], [false, false, false, true]);
    for (const k of names) {
      for (const bad of ['false', 'off', 'no', 'true', 'yes', '2', ' 0']) {
        const before = process.env[k];
        process.env[k] = bad;
        // Before: JAM_ENABLED=false (or off) meant ON and JAM_TRUST_PROXY=true meant off.
        assert.throws(() => configFromEnv(), new RegExp(`${k} must be 0 or 1`), `${k}=${bad}`);
        process.env[k] = before;
      }
    }
  } finally {
    for (const k of names) {
      if (saved[k] === undefined) delete process.env[k];
      else process.env[k] = saved[k];
    }
  }
});
