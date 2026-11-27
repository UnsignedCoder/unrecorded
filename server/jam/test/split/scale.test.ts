/**
 * Phase 11 behaviour that only exists in the split deployment: the Redis key layout (11.2), the
 * write-ahead buffer and stale reads (11.4.1, 11.4.2), reconstruction after a lost shard (11.4.3),
 * the gateway reaper, flags (11.7.1) and draining (11.5). Real Redis, real sockets; skipped when
 * no test Redis is configured (npm run test:split provides one).
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { TEST_CONFIG, TestClient, createRoom, eventually, rest, roomWith, track } from '../helpers.ts';
import { startSplit, testRedis, type SplitServer } from './topology.ts';
import { RedisConnection } from '../../src/redis/RedisClient.ts';
import { RedisStateStore, keys } from '../../src/store/RedisStateStore.ts';
import type { JamConfig } from '../../src/config.ts';

const redis = testRedis();
const SKIP = { skip: redis ? false : 'needs JAM_TEST_REDIS (npm run test:split)' };

async function admin(): Promise<RedisConnection> {
  const c = new RedisConnection({ ...redis!, name: 'test-admin' });
  await c.Open();
  return c;
}

async function withSplit(overrides: Partial<JamConfig>, fn: (s: SplitServer) => Promise<void>): Promise<void> {
  const s = await startSplit({ ...TEST_CONFIG, ...overrides }, redis!);
  try {
    await fn(s);
  } finally {
    await s.close();
  }
}

test('11.2: the room lives in the doc layout: meta hash with TTL, queue zset, participants set, join-ts hash, playhead with a 2 s TTL', SKIP, async () => {
  await withSplit({}, async (s) => {
    const { room, host, guests } = await roomWith(s, 1);
    host.Send('queue_add', { track: track(1) });
    host.Send('queue_add', { track: track(2) });
    await guests[0]!.Saw('state_delta', (p) => p.op === 'queue_add' && p.index === 1);
    host.Send('playback', { action: 'play' });
    const np = await guests[0]!.Saw('state_delta', (p) => p.op === 'now_playing');
    const itemId = np.payload.op === 'now_playing' ? np.payload.now_playing!.item_id : '';
    host.Send('playhead', { item_id: itemId, pos_ms: 1000, sampled_at_server_ms: Date.now(), playing: true });
    await guests[0]!.Saw('playhead');
    const r = await admin();
    try {
      const id = room.session_id;
      assert.equal(await r.Command(['TYPE', keys.meta(id)]), 'hash');
      const ttl = (await r.Command(['PTTL', keys.meta(id)])) as number;
      assert.ok(ttl > 60000, `meta TTL refreshed (${ttl})`);
      assert.equal(await r.Command(['ZCARD', keys.queue(id)]), 1, 'one queued after the first started');
      assert.equal(await r.Command(['SCARD', keys.participants(id)]), 2);
      assert.equal(await r.Command(['HLEN', keys.joined(id)]), 2);
      const pttl = (await r.Command(['PTTL', keys.playhead(id)])) as number;
      assert.ok(pttl > 0 && pttl <= 2000, `playhead TTL ${pttl}`);
      assert.equal(await r.Command(['GET', keys.join(room.join_token)]), id);
      // Only hashes of tokens are stored.
      const meta = JSON.stringify(await r.Command(['HGETALL', keys.meta(id)]));
      assert.ok(!meta.includes(room.host_token) && !meta.includes(host.ParticipantToken));
      // M10-46: the admitted keys live in the meta hash, with hashes of the links they used.
      const admitted = JSON.parse((await r.Command(['HGET', keys.meta(id), 'admitted'])) as string) as Array<{ id: string; joinTokenHash: string }>;
      assert.deepEqual(admitted.map((a) => a.id).sort(), [host.ParticipantId, guests[0]!.ParticipantId].sort());
      assert.ok(admitted.every((a) => /^[0-9a-f]{64}$/.test(a.joinTokenHash)));
      // A record written before the field existed (rolling upgrade) still reads, as "none admitted".
      await r.Command(['HDEL', keys.meta(id), 'admitted']);
      await r.Command(['HSET', keys.meta(id), 'ver', 'pre-m10-46']);
      const old = await new RedisStateStore(r).GetRoom(id);
      assert.deepEqual(old?.admitted, []);
    } finally {
      r.Close();
    }
    for (const c of [host, ...guests]) c.Kill();
    for (const c of [host, ...guests]) c.AssertClean();
  });
});

test('11.1: a room spread over two gateways sees one gap-free seq, and REST on another orchestrator interleaves safely', SKIP, async () => {
  await withSplit({ queueBucket: [100, 100] }, async (s) => {
    const { room, host, guests } = await roomWith(s, 3);
    // REST adds race WebSocket adds from every client: the room lease keeps them serial.
    const adds: Promise<unknown>[] = [];
    for (let i = 0; i < 10; i++) {
      adds.push(rest(s, 'POST', `/v1/rooms/${room.session_id}/queue`, { track: track(100 + i) }, { Authorization: `Bearer ${host.HostToken}` }));
      for (const g of guests) g.Send('queue_add', { track: track(i) });
    }
    await Promise.all(adds);
    const total = 10 + 10 * guests.length;
    for (const c of [host, ...guests]) await c.Saw('state_delta', (p) => p.op === 'queue_add' && p.index === total - 1, 5000);
    const late = await TestClient.Join(s, room.session_id, room.join_token);
    assert.equal(late.Snapshot().queue.length, total);
    for (const c of [host, ...guests, late]) c.Kill();
    for (const c of [host, ...guests, late]) c.AssertClean();
  });
});

test('11.4.3: Redis loses everything; the owner rebuilds the room from its local copy and clients resync to it', SKIP, async () => {
  await withSplit({}, async (s) => {
    const { room, host, guests } = await roomWith(s, 1);
    host.Send('queue_add', { track: track(1) });
    host.Send('chat', { text: 'before the loss' });
    await guests[0]!.Saw('chat_message');
    const r = await admin();
    await r.Command(['FLUSHDB']);
    r.Close();
    // The next command for the room finds it gone and rebuilds it (seq jumps ahead).
    host.Send('queue_add', { track: track(2) });
    const add = await guests[0]!.Saw('state_delta', (p) => p.op === 'queue_add' && p.item.track.video_id === track(2).video_id, 5000);
    assert.ok(guests[0]!.SeqGaps.length >= 1, 'the jump shows up as a gap, which tells the client to resync');
    guests[0]!.Send('resync', {});
    await eventually(() => guests[0]!.Messages.filter((m) => m.type === 'state_snapshot').length >= 2, 3000, 'resync snapshot');
    const snap = guests[0]!.Snapshot();
    assert.deepEqual(snap.queue.map((q) => q.track.video_id), [track(1).video_id, track(2).video_id]);
    assert.equal(snap.recent_chat.at(-1)?.text, 'before the loss');
    assert.ok(add.seq > 1000);
    // The share link works again.
    assert.equal((await rest(s, 'GET', `/v1/join/${room.join_token}`)).status, 200);
    for (const c of [host, ...guests]) c.Kill();
  });
});

test('11.4.3: with no local copy anywhere, a roll call of the gateways rebuilds participants and a host', SKIP, async () => {
  await withSplit({}, async (s) => {
    const { room, host, guests } = await roomWith(s, 2);
    for (const o of s.orchestrators) (o.store as unknown as { Cache: Map<string, unknown> }).Cache.clear();
    const r = await admin();
    await r.Command(['FLUSHDB']);
    r.Close();
    const seq = guests[0]!.Send('chat', { text: 'anyone there?' });
    const changed = await host.Saw('host_changed', (p) => p.reason === 'failover', 5000);
    assert.equal(changed.payload.host_id, host.ParticipantId, 'the earliest attached connection becomes host');
    await host.Saw('host_granted');
    await host.Saw('join_token_rotated');
    // The guest's command went through on the rebuilt room.
    assert.equal((await guests[0]!.Reply(seq, 5000)).type, 'ack');
    guests[1]!.Send('resync', {});
    await eventually(() => guests[1]!.Messages.filter((m) => m.type === 'state_snapshot').length >= 2, 3000, 'resync');
    assert.equal(guests[1]!.Snapshot().participants.length, 3);
    // The rebuild rotated the link, but a member that drops still gets back in with the link it
    // joined with (M10-46: the gateways reported its hash); a new key needs the new link.
    // FLUSHDB also emptied the member sets: wait for the heartbeats, so a disconnect has an owner.
    const a = await admin();
    for (const deadline = Date.now() + 5000; ((await a.Command(['ZCARD', 'jam:orchestrators'])) as number) < 2;) {
      if (Date.now() > deadline) throw new Error('orchestrator heartbeats did not come back');
      await new Promise((r) => setTimeout(r, 50));
    }
    a.Close();
    for (const g of s.gateways) await (g.bus as unknown as { Orchestrators: { Refresh(): Promise<void> } }).Orchestrators.Refresh();
    guests[1]!.Kill();
    await host.Saw('participant_left', (p) => p.participant_id === guests[1]!.ParticipantId, 5000);
    const back = await TestClient.Join(s, room.session_id, room.join_token, { identity: guests[1]!.Id, displayName: 'Guest 2' });
    assert.ok(back.Messages.some((m) => m.type === 'welcome'), 'readmitted with the pre-rebuild link');
    const stranger = await TestClient.Join(s, room.session_id, room.join_token);
    assert.equal((await stranger.WaitClosed()).code, 4004);
    for (const c of [host, ...guests, back, stranger]) c.Kill();
  });
});

test('11.4.1/11.4.2: writes fail fast into the write-ahead buffer, reads stay served from the local copy, replay is in order', SKIP, async () => {
  const conn = new RedisConnection({ ...redis!, name: 'test-wab', commandTimeoutMs: 200 });
  await conn.Open();
  const store = new RedisStateStore(conn, { staleMs: 3000 });
  const s = await startSplit({ ...TEST_CONFIG }, redis!, { orchestrators: 1, gateways: 1 });
  try {
    const created = await createRoom(s);
    const room = (await store.GetRoom(created.session_id))!;
    const r = await admin();
    // Writes block for 1.5 s: each write times out in 200 ms and is buffered.
    await r.Command(['CLIENT', 'PAUSE', 1500, 'WRITE']);
    const t0 = performance.now();
    room.name = 'one';
    await store.PutRoom(room);
    room.name = 'two';
    await store.PutRoom(room);
    assert.ok(performance.now() - t0 < 1000, 'fail fast, not blocked');
    assert.ok(store.BufferedWrites() >= 1);
    assert.equal((await store.GetRoom(room.sessionId))!.name, 'two', 'read-your-writes from the local copy');
    await eventually(() => store.BufferedWrites() === 0, 6000, 'replay');
    const meta = await r.Command(['HGET', keys.meta(room.sessionId), 'name']);
    assert.equal(meta, '"two"', 'the newest write won');
    r.Close();
    // Stale-but-served: with Redis gone, a fresh local copy is served for up to 3 s, then not.
    conn.Close();
    assert.equal((await store.GetRoom(room.sessionId))!.name, 'two');
    await new Promise((res) => setTimeout(res, 3100));
    await assert.rejects(store.GetRoom(room.sessionId));
  } finally {
    conn.Close();
    await s.close();
  }
});

test('reaper: a gateway that dies silently has its participants disconnected, and the host fails over', SKIP, async () => {
  await withSplit({ failoverGraceMs: 300 }, async (s) => {
    const { host, guests } = await roomWith(s, 2);
    // The proxy alternates: host on gateway 0, guests on 1 and 0.
    const victim = s.gateways[0]!;
    await victim.Crash();
    const t0 = Date.now();
    const survivor = guests[0]!; // on gateway 1
    await survivor.Saw('participant_left', (p) => p.participant_id === host.ParticipantId, 16000);
    const changed = await survivor.Saw('host_changed', (p) => p.reason === 'failover', 16000);
    assert.equal(changed.payload.host_id, survivor.ParticipantId);
    assert.ok(Date.now() - t0 < 16000, 'reaped within heartbeat TTL (10 s) + poll + grace');
    for (const c of [host, ...guests]) c.Kill();
  });
});

test('11.7.1: jam_enabled and jam_region_enabled refuse CreateRoom and the handshake, not running rooms', SKIP, async () => {
  await withSplit({}, async (s) => {
    const { room, host } = await roomWith(s, 0);
    const r = await admin();
    try {
      await r.Command(['HSET', 'jam:flags', 'jam_enabled', '0']);
      await new Promise((res) => setTimeout(res, 2100)); // flag cache
      const created = await rest(s, 'POST', '/v1/rooms', {});
      assert.equal(created.status, 503);
      assert.equal(created.body.error.code, 'rate_limited');
      const guest = await TestClient.Join(s, room.session_id, room.join_token);
      assert.equal((await guest.WaitClosed()).code, 4001);
      assert.ok(guest.Messages.some((m) => m.type === 'error' && m.payload.code === 'rate_limited'));
      // The running room keeps working.
      assert.equal((await host.Reply(host.Send('chat', { text: 'still here' }))).type, 'ack');
      await r.Command(['HSET', 'jam:flags', 'jam_enabled', '1', 'jam_region_enabled:local', '0']);
      await new Promise((res) => setTimeout(res, 2100));
      assert.equal((await rest(s, 'POST', '/v1/rooms', {})).status, 503);
      await r.Command(['DEL', 'jam:flags']);
      await new Promise((res) => setTimeout(res, 2100));
      assert.equal((await rest(s, 'POST', '/v1/rooms', {})).status, 201);
    } finally {
      await r.Command(['DEL', 'jam:flags']).catch(() => undefined);
      r.Close();
    }
    host.Kill();
  });
});

test('11.5: a draining gateway closes its sockets with 1001 and clients reconnect to the other one', SKIP, async () => {
  await withSplit({ drainWindowMs: 300, failoverGraceMs: 2000 }, async (s) => {
    const { room, host, guests } = await roomWith(s, 1);
    const g0 = s.gateways[0]!;
    assert.equal((await rest({ port: g0.port } as never, 'GET', '/healthz')).status, 200);
    const drained = g0.gateway.Drain(300);
    await eventually(() => host.Closed, 3000, 'host closed');
    assert.equal(host.Closed!.code, 1001);
    assert.equal((await rest({ port: g0.port } as never, 'GET', '/healthz')).status, 503);
    await drained;
    // The host comes back inside the grace period through the other gateway and keeps the seat.
    const back = await TestClient.Join(s, room.session_id, room.join_token, { identity: host.Id, displayName: 'Host' });
    const w = back.Messages.find((m) => m.type === 'welcome');
    assert.ok(w && w.type === 'welcome' && w.payload.is_host);
    assert.ok(!guests[0]!.Messages.some((m) => m.type === 'host_changed'));
    for (const c of [host, back, ...guests]) c.Kill();
  });
});
