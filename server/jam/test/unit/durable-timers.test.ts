/**
 * ADR-0239: the failover grace timer survives a failed save, a failed handler and a crash of the
 * orchestrator running it. RedisTimers runs against a small in-memory stand-in for the sorted-set
 * commands it uses (the real-Redis path is covered by test:split); LocalTimers runs as is.
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { RedisTimers } from '../../src/cluster/Coordination.ts';
import { LocalTimers, type DueTimer } from '../../src/orchestrator/Timers.ts';
import { RedisDownError, type RedisConnection } from '../../src/redis/RedisClient.ts';
import type { RespArg, RespValue } from '../../src/redis/Resp.ts';

/** The sorted-set subset RedisTimers uses, with an outage switch. */
class FakeRedis {
  readonly Set = new Map<string, number>();
  bDown = false;
  Ready = true;
  Calls: string[] = [];

  async Command(args: RespArg[]): Promise<RespValue> {
    const [cmd] = args;
    this.Calls.push(String(cmd));
    if (this.bDown) throw new RedisDownError();
    switch (cmd) {
      case 'ZADD':
        this.Set.set(String(args[3]), Number(args[2]));
        return 1;
      case 'ZREM':
        return this.Set.delete(String(args[2])) ? 1 : 0;
      case 'ZRANGEBYSCORE': {
        const max = Number(args[3]);
        return [...this.Set.entries()].filter(([, s]) => s <= max).sort((a, b) => a[1] - b[1]).map(([m]) => m);
      }
      case 'EVAL': {
        const member = String(args[4]);
        const score = this.Set.get(member);
        if (args.length === 7) {
          // claim: due by ARGV[2] -> move to ARGV[3]
          if (score === undefined || score > Number(args[5])) return 0;
          this.Set.set(member, Number(args[6]));
          return 1;
        }
        // done: remove if the score is still the lease end
        if (score === undefined || score !== Number(args[5])) return 0;
        this.Set.delete(member);
        return 1;
      }
    }
    throw new Error(`unexpected ${String(cmd)}`);
  }
}

const asConn = (f: FakeRedis): RedisConnection => f as unknown as RedisConnection;

async function eventually(fn: () => boolean, timeoutMs = 3000, what = 'condition'): Promise<void> {
  const deadline = Date.now() + timeoutMs;
  while (!fn()) {
    if (Date.now() > deadline) throw new Error(`timed out waiting for ${what}`);
    await new Promise((r) => setTimeout(r, 10));
  }
}

test('RedisTimers: a schedule Redis refused is re-sent until it lands, then fires', async () => {
  const redis = new FakeRedis();
  const timers = new RedisTimers(asConn(redis), { pollMs: 10, leaseMs: 200 });
  const fired: DueTimer[] = [];
  timers.Start((t) => {
    fired.push(t);
  });
  redis.bDown = true;
  timers.Schedule('grace', 'room1', 30);
  await eventually(() => redis.Calls.includes('ZADD'), 1000, 'first ZADD');
  assert.equal(timers.PendingWrites, 1, 'kept for retry, not just logged');
  await new Promise((r) => setTimeout(r, 80));
  assert.equal(fired.length, 0);
  redis.bDown = false;
  await eventually(() => fired.length === 1, 2000, 'the timer to fire after Redis came back');
  assert.deepEqual(fired[0], { kind: 'grace', sessionId: 'room1' });
  assert.equal(timers.PendingWrites, 0);
  await eventually(() => redis.Set.size === 0, 1000, 'removal after the handler finished');
  timers.Stop();
});

test('RedisTimers: a cancel after a refused schedule wins (the newest intent per timer)', async () => {
  const redis = new FakeRedis();
  const timers = new RedisTimers(asConn(redis), { pollMs: 10, leaseMs: 200 });
  let fired = 0;
  timers.Start(() => {
    fired++;
  });
  redis.bDown = true;
  timers.Schedule('grace', 'room1', 20);
  timers.Cancel('grace', 'room1');
  redis.bDown = false;
  await eventually(() => timers.PendingWrites === 0, 1000, 'the cancel to land');
  await new Promise((r) => setTimeout(r, 100));
  assert.equal(fired, 0);
  assert.equal(redis.Set.size, 0);
  timers.Stop();
});

test('RedisTimers: a handler that fails gets the timer again after the lease', async () => {
  const redis = new FakeRedis();
  const timers = new RedisTimers(asConn(redis), { pollMs: 10, leaseMs: 100 });
  let calls = 0;
  timers.Start(async () => {
    calls++;
    if (calls === 1) throw new Error('store write failed');
  });
  timers.Schedule('grace', 'room1', 0);
  await eventually(() => calls === 2, 2000, 'the second delivery');
  await eventually(() => redis.Set.size === 0, 1000, 'removal after the successful run');
  await new Promise((r) => setTimeout(r, 150));
  assert.equal(calls, 2, 'done means done');
  timers.Stop();
});

test('RedisTimers: an orchestrator that dies mid-run leaves the timer to another one', async () => {
  const redis = new FakeRedis();
  const a = new RedisTimers(asConn(redis), { pollMs: 10, leaseMs: 150 });
  const b = new RedisTimers(asConn(redis), { pollMs: 10, leaseMs: 150 });
  let aRan = 0;
  let bRan = 0;
  a.Start(() => {
    aRan++;
    return new Promise<void>(() => undefined); // never finishes: the process "died" here
  });
  a.Schedule('grace', 'room1', 0);
  await eventually(() => aRan === 1, 1000, 'a to claim it');
  a.Stop();
  b.Start(() => {
    bRan++;
  });
  await eventually(() => bRan === 1, 2000, 'b to run it after the lease');
  await eventually(() => redis.Set.size === 0, 1000, 'removal');
  b.Stop();
});

test('RedisTimers: a timer rescheduled while it ran is not removed by the old run', async () => {
  const redis = new FakeRedis();
  const timers = new RedisTimers(asConn(redis), { pollMs: 10, leaseMs: 500 });
  let calls = 0;
  timers.Start(async () => {
    calls++;
    if (calls === 1) timers.Schedule('grace', 'room1', 60_000); // the host left again meanwhile
  });
  timers.Schedule('grace', 'room1', 0);
  await eventually(() => calls === 1, 1000, 'first run');
  await new Promise((r) => setTimeout(r, 100));
  assert.ok(redis.Set.has('grace|room1'), 'the new schedule survives the old run finishing');
  timers.Stop();
});

test('LocalTimers: a failed handler is retried; a cancel stops the retries', async () => {
  const timers = new LocalTimers(20, 5);
  let calls = 0;
  timers.Start(async () => {
    calls++;
    if (calls < 3) throw new Error('store write failed');
  });
  timers.Schedule('grace', 'room1', 0);
  await eventually(() => calls === 3, 1000, 'two retries');
  await new Promise((r) => setTimeout(r, 80));
  assert.equal(calls, 3);

  let cancelled = 0;
  timers.Stop();
  timers.Start(async () => {
    cancelled++;
    throw new Error('always fails');
  });
  timers.Schedule('grace', 'room2', 0);
  await eventually(() => cancelled === 1, 1000, 'first delivery');
  timers.Cancel('grace', 'room2');
  await new Promise((r) => setTimeout(r, 100));
  assert.equal(cancelled, 1, 'no retry after Cancel');
  timers.Stop();
});

test('LocalTimers: a run that fails after Cancel and a new Schedule does not replace the new timer', async () => {
  const timers = new LocalTimers(20, 5);
  let calls = 0;
  let failFirst: (e: Error) => void = () => {};
  timers.Start(() => {
    calls++;
    if (calls === 1) return new Promise<void>((_resolve, reject) => { failFirst = reject; });
    return undefined;
  });
  timers.Schedule('grace', 'room1', 0);
  await eventually(() => calls === 1, 1000, 'first delivery');
  timers.Cancel('grace', 'room1');
  timers.Schedule('grace', 'room1', 60_000); // the new grace period: due in a minute, not now
  failFirst(new Error('store write failed'));
  await new Promise((r) => setTimeout(r, 120));
  assert.equal(calls, 1, 'the old run is not retried in place of the new timer');
  timers.Stop();
});
