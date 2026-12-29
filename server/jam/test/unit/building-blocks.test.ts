/**
 * Unit tests for the pieces under the orchestrator and gateway: token buckets, text cleaning,
 * the image-host allowlist, the per-room lock, Bus ordering, StateStore copy semantics, crypto.
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { generateKeyPairSync, sign } from 'node:crypto';
import { TokenBucket } from '../../src/util/TokenBucket.ts';
import { cleanText, allowImageUrl, allowChannelId } from '../../src/orchestrator/identity.ts';
import { KeyedLock } from '../../src/util/KeyedLock.ts';
import { InProcessBus } from '../../src/bus/InProcessBus.ts';
import { TOPIC_GATEWAY, type ToGateway } from '../../src/bus/Bus.ts';
import { InMemoryStateStore } from '../../src/store/InMemoryStateStore.ts';
import { emptyStats, type RoomRecord } from '../../src/store/StateStore.ts';
import { verifyEd25519, helloSigningInput, participantIdFor, hashEquals, hashSecret } from '../../src/util/crypto.ts';
import { serverNow } from '../../src/clock.ts';
import { request, Agent } from 'node:http';
import { connect } from 'node:net';
import { startMetricsServer } from '../../src/http/Edge.ts';
import { JamMetrics } from '../../src/metrics/Metrics.ts';

test('token bucket: burst, then refill at the rate (reactions 10 / 3 per s)', () => {
  let t = 0;
  const b = new TokenBucket(10, 3, () => t);
  for (let i = 0; i < 10; i++) assert.equal(b.Take(), 0);
  const wait = b.Take();
  assert.ok(wait > 300 && wait <= 334, `retry after ${wait}`);
  t += 334;
  assert.equal(b.Take(), 0);
  t += 100000;
  for (let i = 0; i < 10; i++) assert.equal(b.Take(), 0, 'refill caps at the burst');
  assert.ok(b.Take() > 0);
});

test('token bucket: chat 5 / 1 per s', () => {
  let t = 0;
  const b = new TokenBucket(5, 1, () => t);
  for (let i = 0; i < 5; i++) assert.equal(b.Take(), 0);
  assert.equal(b.Take(), 1000);
  t += 1000;
  assert.equal(b.Take(), 0);
});

test('cleanText strips controls, bidi overrides and zero-width characters, keeps ZWJ emoji', () => {
  const c = String.fromCharCode;
  assert.equal(cleanText(`a${c(0)}b${c(0x1b)}[31mc`, 64), 'a b [31mc');
  assert.equal(cleanText(`admin${c(0x202e)}txt.exe`, 64), 'admintxt.exe');
  assert.equal(cleanText(`ad${c(0x200b)}min${c(0x2066)}`, 64), 'admin');
  const family = String.fromCodePoint(0x1f468, 0x200d, 0x1f469, 0x200d, 0x1f467);
  assert.equal(cleanText(family, 64), family);
  assert.equal(cleanText('  many    spaces  ', 64), 'many spaces');
  assert.equal(cleanText('line1\n\n\n\nline2', 500, true), 'line1\n\nline2');
  assert.equal(cleanText('line1\nline2', 64), 'line1 line2');
  assert.equal(cleanText('e\u0301', 64), '\u00e9', 'NFC');
  assert.equal(Array.from(cleanText(String.fromCodePoint(0x1f525).repeat(100), 64)).length, 64);
});

test('image URLs: only https on *.ytimg.com / *.ggpht.com, no userinfo, ports or look-alikes', () => {
  assert.equal(allowImageUrl('https://i.ytimg.com/vi/x/hq.jpg'), 'https://i.ytimg.com/vi/x/hq.jpg');
  assert.equal(allowImageUrl('https://yt3.ggpht.com/a=s88'), 'https://yt3.ggpht.com/a=s88');
  for (const bad of [
    'http://i.ytimg.com/x.jpg',
    'https://ytimg.com.evil.example/x.jpg',
    'https://evilytimg.com/x.jpg',
    'https://user@i.ytimg.com/x.jpg',
    'https://i.ytimg.com:8443/x.jpg',
    'javascript:alert(1)',
    'data:image/png;base64,AAAA',
    'file:///C:/Windows/win.ini',
    '//i.ytimg.com/x.jpg',
    'https://i.ytimg.com/' + 'a'.repeat(600),
  ]) assert.equal(allowImageUrl(bad), undefined, bad);
});

test('channel ids must have the YouTube shape', () => {
  assert.equal(allowChannelId('UC' + 'a'.repeat(22)), 'UC' + 'a'.repeat(22));
  assert.equal(allowChannelId('UC' + 'a'.repeat(21)), undefined);
  assert.equal(allowChannelId('XX' + 'a'.repeat(22)), undefined);
});

test('KeyedLock runs work for one key in order and other keys independently', async () => {
  const lock = new KeyedLock();
  const order: string[] = [];
  const slow = lock.Run('a', async () => {
    await new Promise((r) => setTimeout(r, 30));
    order.push('a1');
  });
  const fast = lock.Run('a', async () => order.push('a2'));
  const other = lock.Run('b', async () => order.push('b1'));
  const failing = lock.Run('a', async () => {
    throw new Error('boom');
  });
  const after = lock.Run('a', async () => order.push('a3'));
  await Promise.all([slow, fast, other, after, failing.catch(() => undefined)]);
  assert.deepEqual(order, ['b1', 'a1', 'a2', 'a3']);
});

test('InProcessBus delivers in publish order, never inside Publish', async () => {
  const bus = new InProcessBus();
  const seen: string[] = [];
  bus.Subscribe(TOPIC_GATEWAY, (m: ToGateway) => {
    seen.push(m.kind === 'close' ? m.reason : m.kind);
    if (m.kind === 'close' && m.reason === 'first') bus.Publish(TOPIC_GATEWAY, { kind: 'close', sessionId: 's', connId: 'x', code: 1000, reason: 'nested' });
  });
  bus.Publish(TOPIC_GATEWAY, { kind: 'close', sessionId: 's', connId: 'x', code: 1000, reason: 'first' });
  bus.Publish(TOPIC_GATEWAY, { kind: 'close', sessionId: 's', connId: 'x', code: 1000, reason: 'second' });
  assert.deepEqual(seen, [], 'nothing delivered synchronously');
  await bus.Drain();
  assert.deepEqual(seen, ['first', 'second', 'nested']);
});

test('InMemoryStateStore returns copies and keeps the join-token index in step', async () => {
  const store = new InMemoryStateStore();
  const now = serverNow();
  const room: RoomRecord = {
    sessionId: 's'.repeat(22), joinToken: 'j'.repeat(22), name: 'r', createdAtMs: now, lastActivityMs: now, hostId: null, bHostClaimed: false,
    hostTokenHash: 'h', participants: [], firstJoined: [], queue: [], nowPlaying: null,
    playback: { status: 'stopped', item_id: null, pos_ms: 0, at_server_ms: now }, chat: [], denylist: [], admitted: [], appliedCommands: [], nextItem: 1, nextMessage: 1,
    seq: 0, stats: emptyStats(), hostLostAtMs: null,
  };
  await store.PutRoom(room);
  const copy = (await store.GetRoom(room.sessionId))!;
  copy.name = 'changed';
  assert.equal((await store.GetRoom(room.sessionId))!.name, 'r');
  assert.equal(await store.FindRoomByJoinToken('j'.repeat(22)), room.sessionId);
  copy.joinToken = 'k'.repeat(22);
  await store.PutRoom(copy);
  assert.equal(await store.FindRoomByJoinToken('j'.repeat(22)), null);
  assert.equal(await store.FindRoomByJoinToken('k'.repeat(22)), room.sessionId);
  await store.DeleteRoom(room.sessionId);
  assert.equal(await store.CountRooms(), 0);
  assert.equal(await store.FindRoomByJoinToken('k'.repeat(22)), null);
});

test('Ed25519: verifies our signing input, rejects tampering, wrong lengths and non-canonical base64url', () => {
  const { publicKey, privateKey } = generateKeyPairSync('ed25519');
  const pk = (publicKey.export({ format: 'jwk' }) as { x: string }).x;
  const data = helloSigningInput('s'.repeat(22), 'n'.repeat(43), pk);
  const sig = sign(null, data, privateKey).toString('base64url');
  assert.ok(verifyEd25519(pk, sig, data));
  assert.equal(verifyEd25519(pk, sig, helloSigningInput('t'.repeat(22), 'n'.repeat(43), pk)), false);
  assert.equal(verifyEd25519(pk.slice(0, 42), sig, data), false);
  assert.equal(verifyEd25519(pk, sig.slice(0, 85), data), false);
  assert.equal(verifyEd25519(pk, sig.slice(0, 85) + (sig.endsWith('A') ? 'B' : 'A'), data), false);
  assert.equal(verifyEd25519('A'.repeat(43), sig, data), false);
});

test('participant ids are stable per room and key; hash comparison is exact', () => {
  assert.equal(participantIdFor('a'.repeat(22), 'k'.repeat(43)), participantIdFor('a'.repeat(22), 'k'.repeat(43)));
  assert.notEqual(participantIdFor('a'.repeat(22), 'k'.repeat(43)), participantIdFor('b'.repeat(22), 'k'.repeat(43)));
  assert.equal(participantIdFor('a'.repeat(22), 'k'.repeat(43)).length, 22);
  assert.ok(hashEquals(hashSecret('x'), hashSecret('x')));
  assert.equal(hashEquals(hashSecret('x'), hashSecret('y')), false);
  assert.equal(hashEquals('ab', 'abc'), false);
});

test('serverNow is monotonic and close to the wall clock', () => {
  let last = serverNow();
  for (let i = 0; i < 1000; i++) {
    const t = serverNow();
    assert.ok(t >= last);
    last = t;
  }
  assert.ok(Math.abs(serverNow() - Date.now()) < 1000);
});

test('metrics listener: close() stops listening and ends open keep-alive connections', async () => {
  const server = await startMetricsServer(new JamMetrics('test'), '127.0.0.1', 0);
  const agent = new Agent({ keepAlive: true });
  const status = await new Promise<number>((resolve, reject) => {
    request({ host: '127.0.0.1', port: server.port, path: '/metrics', agent }, (res) => {
      res.resume();
      res.on('end', () => resolve(res.statusCode ?? 0));
    }).on('error', reject).end();
  });
  assert.equal(status, 200);
  // A keep-alive socket is still open here: close() must neither hang on it nor accept new ones.
  await Promise.race([server.close(), new Promise((_, reject) => setTimeout(() => reject(new Error('close() hung on an open connection')), 3000))]);
  const refused = await new Promise<boolean>((resolve) => {
    const s = connect(server.port, '127.0.0.1');
    s.on('connect', () => {
      s.destroy();
      resolve(false);
    });
    s.on('error', () => resolve(true));
  });
  assert.ok(refused, 'no connection accepted after close()');
  agent.destroy();
});
