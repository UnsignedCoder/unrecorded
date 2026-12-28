/**
 * RedisStateStore's read contract (StateStore.ts): GetRoom and Peek hand out the cached object, so
 * a lock holder that fails half way must leave no trace of its change behind Invalidate, including
 * while one of our writes waits in the write-ahead buffer (Redis down). Runs against a connection
 * that is down; the full Redis path is covered by test:split.
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { RedisStateStore } from '../../src/store/RedisStateStore.ts';
import { emptyStats, type RoomRecord } from '../../src/store/StateStore.ts';
import { RedisDownError, type RedisConnection } from '../../src/redis/RedisClient.ts';
import { serverNow } from '../../src/clock.ts';

/** A connection that never became ready: every command fails as an outage. */
class DownRedis {
  Ready = false;
  on(): this {
    return this;
  }
  async Command(): Promise<never> {
    throw new RedisDownError();
  }
  async Pipeline(): Promise<never> {
    throw new RedisDownError();
  }
  async Transaction(): Promise<never> {
    throw new RedisDownError();
  }
}

function makeRoom(): RoomRecord {
  const now = serverNow();
  return {
    sessionId: 's'.repeat(22), joinToken: 'j'.repeat(22), name: 'r', createdAtMs: now, lastActivityMs: now, hostId: null, bHostClaimed: false,
    hostTokenHash: 'h', participants: [], firstJoined: [], queue: [], nowPlaying: null,
    playback: { status: 'stopped', item_id: null, pos_ms: 0, at_server_ms: now }, chat: [], denylist: [], admitted: [], appliedCommands: [], nextItem: 1, nextMessage: 1,
    seq: 0, stats: emptyStats(), hostLostAtMs: null,
  };
}

test('RedisStateStore: Invalidate after a failed change puts back our buffered write, not the half-changed object', async () => {
  const store = new RedisStateStore(new DownRedis() as unknown as RedisConnection);
  const room = makeRoom();
  await store.PutRoom(room);
  assert.equal(store.BufferedWrites(), 1, 'Redis is down: the write waits in the buffer');

  // The documented contract: the cached object itself, not a copy (no clone per command).
  const held = (await store.GetRoom(room.sessionId))!;
  assert.equal(held, await store.GetRoom(room.sessionId));

  // A lock holder changes the room, then fails before PutRoom.
  held.name = 'half';
  held.seq = 99;
  held.queue.push({ item_id: 'q1', track: { video_id: 'v'.repeat(11), title: 't', artist: 'a', duration_ms: 1000 }, added_by: 'p', added_at_ms: 1 } as RoomRecord['queue'][number]);
  store.Invalidate(room.sessionId);

  const after = (await store.GetRoom(room.sessionId))!;
  assert.equal(after.name, 'r', 'the failed change is gone (before: "half")');
  assert.equal(after.seq, 0);
  assert.deepEqual(after.queue, []);
  assert.notEqual(after, held, 'the failed holder\'s object is no longer the cache');

  // And the buffered write itself was not touched by the restore or by later changes.
  after.name = 'next';
  store.Invalidate(room.sessionId);
  assert.equal((await store.GetRoom(room.sessionId))!.name, 'r');
});

test('RedisStateStore: LocalCopy is a copy', async () => {
  const store = new RedisStateStore(new DownRedis() as unknown as RedisConnection);
  const room = makeRoom();
  await store.PutRoom(room);
  const copy = store.LocalCopy(room.sessionId)!;
  copy.name = 'changed';
  assert.equal((await store.GetRoom(room.sessionId))!.name, 'r');
});

test('RedisStateStore: Invalidate with nothing buffered drops the local copy', async () => {
  const store = new RedisStateStore(new DownRedis() as unknown as RedisConnection);
  const room = makeRoom();
  await store.PutRoom(room);
  await store.DeleteRoom(room.sessionId);
  store.Invalidate(room.sessionId);
  assert.equal(store.LocalCopy(room.sessionId), null);
});
