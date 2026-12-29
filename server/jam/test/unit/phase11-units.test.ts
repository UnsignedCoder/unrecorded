/**
 * Unit tests for the Phase 11 building blocks that need no Redis: the RESP codec, the write-ahead
 * buffer, rendezvous hashing and the flags.
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { encodeCommand, MAX_LINE_BYTES, RespError, RespParser, RespProtocolError } from '../../src/redis/Resp.ts';
import { WriteAheadBuffer } from '../../src/redis/WriteAheadBuffer.ts';
import { rendezvous } from '../../src/cluster/Membership.ts';
import { Flags } from '../../src/flags/Flags.ts';

test('RESP: commands encode as arrays of bulk strings', () => {
  assert.equal(encodeCommand(['SET', 'k', 'é', 5]).toString('utf8'), '*4\r\n$3\r\nSET\r\n$1\r\nk\r\n$2\r\né\r\n$1\r\n5\r\n');
});

test('RESP: replies parse across arbitrary chunk boundaries', () => {
  const wire = Buffer.from('+OK\r\n:42\r\n$5\r\nhello\r\n$-1\r\n*2\r\n$1\r\na\r\n*1\r\n:-7\r\n-ERR nope\r\n*-1\r\n');
  for (let cut = 1; cut < wire.length; cut++) {
    const p = new RespParser();
    const out = [...p.Feed(wire.subarray(0, cut)), ...p.Feed(wire.subarray(cut))];
    assert.equal(out.length, 7, `cut at ${cut}`);
    assert.deepEqual(out.slice(0, 5), ['OK', 42, 'hello', null, ['a', [-7]]]);
    assert.ok(out[5] instanceof RespError && out[5].Message === 'ERR nope');
    assert.equal(out[6], null);
  }
});

test('RESP: integers take the sign the spec allows, + included', () => {
  assert.deepEqual(new RespParser().Feed(Buffer.from(':+7\r\n:-7\r\n:7\r\n:+0\r\n')), [7, -7, 7, 0]);
});

test('RESP: hostile replies are refused, not allocated', () => {
  assert.throws(() => new RespParser().Feed(Buffer.from('$999999999\r\n')), RespProtocolError);
  assert.throws(() => new RespParser().Feed(Buffer.from('*99999999\r\n')), RespProtocolError);
  assert.throws(() => new RespParser().Feed(Buffer.from('?x\r\n')), RespProtocolError);
  assert.throws(() => new RespParser().Feed(Buffer.from(':1e9\r\n')), RespProtocolError);
  for (const bad of [':\r\n', ':+\r\n', ':-\r\n', ':+-1\r\n', ': 1\r\n', ':0x1\r\n', ':9007199254740993\r\n']) {
    assert.throws(() => new RespParser().Feed(Buffer.from(bad)), RespProtocolError, JSON.stringify(bad));
  }
  assert.throws(() => new RespParser().Feed(Buffer.from('*1\r\n'.repeat(20))), RespProtocolError);
  assert.throws(() => new RespParser().Feed(Buffer.alloc(70000, 0x41)), RespProtocolError);
});

test('RESP: the line cap holds whether or not the CRLF came with the line (ADR-0236)', () => {
  const longLine = Buffer.from('+' + 'a'.repeat(MAX_LINE_BYTES) + '\r\n'); // one byte over: type byte + cap
  // All at once, CRLF included: this used to pass.
  assert.throws(() => new RespParser().Feed(longLine), RespProtocolError);
  // Split anywhere: always refused, never accepted.
  for (const cut of [1, 1000, 60000, longLine.length - 2, longLine.length - 1]) {
    const p = new RespParser();
    assert.throws(() => {
      p.Feed(longLine.subarray(0, cut));
      p.Feed(longLine.subarray(cut));
    }, RespProtocolError, `cut at ${cut}`);
  }
  // Exactly at the cap: accepted however it is split, including between the CR and the LF.
  const atCap = Buffer.from('+' + 'b'.repeat(MAX_LINE_BYTES - 1) + '\r\n');
  for (const cut of [0, 1, 30000, atCap.length - 2, atCap.length - 1, atCap.length]) {
    const p = new RespParser();
    const out = [...p.Feed(atCap.subarray(0, cut)), ...p.Feed(atCap.subarray(cut))];
    assert.equal(out.length, 1, `cut at ${cut}`);
    assert.equal((out[0] as string).length, MAX_LINE_BYTES - 1);
  }
  // Error replies and length lines go through the same cap.
  assert.throws(() => new RespParser().Feed(Buffer.from('-' + 'e'.repeat(MAX_LINE_BYTES) + '\r\n')), RespProtocolError);
});

test('write-ahead buffer: replays in order, stops at the first failure, coalesces per key, drops past the caps', async () => {
  const applied: string[] = [];
  let bFail = false;
  const b = new WriteAheadBuffer<string>({ name: 't', maxEntries: 3, maxAgeMs: 60000, bCoalesce: false }, async (_k, v) => {
    if (bFail) throw new Error('down');
    applied.push(v);
  });
  b.Push('a', '1');
  b.Push('b', '2');
  bFail = true;
  assert.equal(await b.Replay(), false);
  assert.equal(b.Size, 2);
  b.Push('c', '3');
  b.Push('d', '4'); // over the cap: '1' is dropped
  bFail = false;
  assert.equal(await b.Replay(), true);
  assert.deepEqual(applied, ['2', '3', '4']);

  const c = new WriteAheadBuffer<string>({ name: 'c', maxEntries: 10, maxAgeMs: 60000, bCoalesce: true }, async (_k, v) => void applied.push(v));
  applied.length = 0;
  c.Push('room1', 'v1');
  c.Push('room2', 'w1');
  c.Push('room1', 'v2');
  assert.equal(c.Size, 2);
  await c.Replay();
  assert.deepEqual(applied, ['w1', 'v2'], 'newest write per key, at the position of the newest write');

  const old = new WriteAheadBuffer<string>({ name: 'o', maxEntries: 10, maxAgeMs: 1, bCoalesce: false }, async (_k, v) => void applied.push(v));
  applied.length = 0;
  old.Push('x', 'stale');
  await new Promise((r) => setTimeout(r, 10));
  assert.equal(await old.Replay(), true);
  assert.deepEqual(applied, [], 'too old to be useful');
});

test('rendezvous hashing: stable, spread, and only the departed member\'s rooms move', () => {
  const members = ['o1', 'o2', 'o3', 'o4'];
  const rooms = Array.from({ length: 4000 }, (_, i) => `room${i}`);
  const owner = new Map(rooms.map((r) => [r, rendezvous(r, members)!]));
  const counts = new Map<string, number>();
  for (const o of owner.values()) counts.set(o, (counts.get(o) ?? 0) + 1);
  for (const m of members) assert.ok((counts.get(m) ?? 0) > 800 && (counts.get(m) ?? 0) < 1200, `${m}: ${counts.get(m)}`);
  const after = members.filter((m) => m !== 'o3');
  for (const r of rooms) {
    const now = rendezvous(r, after)!;
    if (owner.get(r) !== 'o3') assert.equal(now, owner.get(r), 'rooms of the others stay put');
  }
  assert.equal(rendezvous('x', []), null);
});

test('flags: defaults, runtime overrides, last known values when the source fails', async () => {
  let values: Record<string, string> = {};
  let bBroken = false;
  const f = new Flags('eu-1', { jamEnabled: true, regionEnabled: true }, { Read: async () => {
    if (bBroken) throw new Error('down');
    return values;
  } }, 0);
  assert.deepEqual(await f.Check(), { ok: true });
  values = { 'jam_region_enabled:eu-1': '0' };
  assert.deepEqual(await f.Check(), { ok: false, flag: 'jam_region_enabled' });
  values = { 'jam_region_enabled:us-1': '0' };
  assert.deepEqual(await f.Check(), { ok: true }, 'another region is not ours');
  values = { jam_enabled: '0' };
  assert.deepEqual(await f.Check(), { ok: false, flag: 'jam_enabled' });
  bBroken = true;
  assert.deepEqual(await f.Check(), { ok: false, flag: 'jam_enabled' }, 'last known value stays');
  const off = new Flags('x', { jamEnabled: false, regionEnabled: true });
  assert.equal((await off.Check()).ok, false);
});
