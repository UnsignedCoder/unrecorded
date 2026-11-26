/**
 * The shared pieces stateless orchestrators need (11.1, ADR-0091):
 *
 * - RedisRoomLock: a per-room lease (`jam:{id}:lock`, SET NX PX, released by a compare-and-delete
 *   script) on top of the in-process FIFO, so a REST call on one orchestrator and a WebSocket
 *   command on another never interleave. If Redis is unreachable it degrades to the local lock
 *   (counted), which is safe as long as rooms keep their owner, the normal case.
 * - RedisTimers: the failover grace as members of `jam:timers` (score = due time); every
 *   orchestrator polls, and the one whose ZREM succeeds runs it, so a timer survives its creator.
 * - Reaper: finds gateways whose heartbeat expired and disconnects the participants they served.
 * - RedisFlagSource and RedisSummarySink.
 */
import type { RoomLock } from '../util/RoomLock.ts';
import { KeyedLock } from '../util/KeyedLock.ts';
import type { DueTimer, TimerService } from '../orchestrator/Timers.ts';
import { RedisDownError, RedisTimeoutError, type RedisConnection } from '../redis/RedisClient.ts';
import { WriteAheadBuffer } from '../redis/WriteAheadBuffer.ts';
import type { FlagSource } from '../flags/Flags.ts';
import type { RoomSummary, SummarySink } from '../persist/Summary.ts';
import type { JamMetrics } from '../metrics/Metrics.ts';
import { MEMBER_KEYS } from './Membership.ts';
import { channels } from '../bus/RedisBus.ts';
import { randomSecret } from '../util/crypto.ts';
import { log } from '../util/log.ts';

/** Deletes the lock only if we still hold it. */
const RELEASE_SCRIPT = "if redis.call('get', KEYS[1]) == ARGV[1] then return redis.call('del', KEYS[1]) else return 0 end";

/** Redis lease per room over a local FIFO. */
export class RedisRoomLock implements RoomLock {
  private readonly Local = new KeyedLock();
  private readonly Conn: RedisConnection;
  private readonly LeaseMs: number;
  private readonly WaitMs: number;
  private readonly Metrics: JamMetrics | null;

  constructor(conn: RedisConnection, metrics: JamMetrics | null = null, leaseMs = 2000, waitMs = 2500) {
    this.Conn = conn;
    this.Metrics = metrics;
    this.LeaseMs = leaseMs;
    this.WaitMs = waitMs;
  }

  Run<T>(key: string, fn: () => Promise<T>): Promise<T> {
    return this.Local.Run(key, async () => {
      const lockKey = `jam:{${key}}:lock`;
      const token = randomSecret();
      const t0 = performance.now();
      let bHeld = false;
      for (;;) {
        try {
          bHeld = (await this.Conn.Command(['SET', lockKey, token, 'NX', 'PX', this.LeaseMs])) === 'OK';
        } catch (e) {
          if (!(e instanceof RedisDownError || e instanceof RedisTimeoutError)) throw e;
          this.Metrics?.LockDegraded.inc();
          break; // Redis is out: carry on under the local lock (fail fast, never block the room)
        }
        if (bHeld) break;
        if (performance.now() - t0 > this.WaitMs) throw new Error('room lock busy');
        await new Promise((r) => setTimeout(r, 3 + Math.random() * 5));
      }
      this.Metrics?.LockWaitSeconds.observe((performance.now() - t0) / 1000);
      try {
        return await fn();
      } finally {
        if (bHeld) this.Conn.Command(['EVAL', RELEASE_SCRIPT, 1, lockKey, token]).catch(() => undefined);
      }
    });
  }
}

const TIMERS_KEY = 'jam:timers';

/** Timers in a Redis sorted set, claimable by any orchestrator. */
export class RedisTimers implements TimerService {
  private readonly Conn: RedisConnection;
  private readonly PollMs: number;
  private Timer: NodeJS.Timeout | null = null;
  private OnDue: ((t: DueTimer) => void) | null = null;
  private bPolling = false;

  constructor(conn: RedisConnection, pollMs = 50) {
    this.Conn = conn;
    this.PollMs = pollMs;
  }

  Start(onDue: (t: DueTimer) => void): void {
    this.OnDue = onDue;
    this.Timer = setInterval(() => void this.Poll(), this.PollMs);
    this.Timer.unref();
  }

  Stop(): void {
    if (this.Timer) clearInterval(this.Timer);
    this.OnDue = null;
  }

  Schedule(kind: string, sessionId: string, delayMs: number): void {
    this.Conn.Command(['ZADD', TIMERS_KEY, Date.now() + delayMs, `${kind}|${sessionId}`]).catch((e: unknown) => log('warn', 'timers.schedule_failed', { kind, err: String(e).slice(0, 80) }));
  }

  Cancel(kind: string, sessionId: string): void {
    this.Conn.Command(['ZREM', TIMERS_KEY, `${kind}|${sessionId}`]).catch(() => undefined);
  }

  private async Poll(): Promise<void> {
    if (this.bPolling || !this.Conn.Ready) return;
    this.bPolling = true;
    try {
      const due = await this.Conn.Command(['ZRANGEBYSCORE', TIMERS_KEY, '-inf', Date.now(), 'LIMIT', 0, 50]);
      if (!Array.isArray(due)) return;
      for (const member of due) {
        if (typeof member !== 'string') continue;
        // Whoever removes it runs it: exactly one orchestrator fires each timer.
        if ((await this.Conn.Command(['ZREM', TIMERS_KEY, member])) !== 1) continue;
        const i = member.indexOf('|');
        if (i > 0) this.OnDue?.({ kind: member.slice(0, i), sessionId: member.slice(i + 1) });
      }
    } catch {
      // next poll
    } finally {
      this.bPolling = false;
    }
  }
}

/** Marks the participants of dead gateways as disconnected. */
export class Reaper {
  private readonly Conn: RedisConnection;
  private readonly Reap: (sessionId: string, gatewayId: string) => Promise<void>;
  private readonly Metrics: JamMetrics | null;
  private Timer: NodeJS.Timeout | null = null;

  constructor(conn: RedisConnection, reap: (sessionId: string, gatewayId: string) => Promise<void>, metrics: JamMetrics | null = null) {
    this.Conn = conn;
    this.Reap = reap;
    this.Metrics = metrics;
  }

  Start(pollMs = 1000): void {
    this.Timer = setInterval(() => void this.Poll().catch(() => undefined), pollMs);
    this.Timer.unref();
  }

  Stop(): void {
    if (this.Timer) clearInterval(this.Timer);
  }

  async Poll(): Promise<void> {
    const dead = await this.Conn.Command(['ZRANGEBYSCORE', MEMBER_KEYS.gateways, '-inf', Date.now()]);
    if (!Array.isArray(dead)) return;
    for (const gw of dead) {
      if (typeof gw !== 'string') continue;
      if ((await this.Conn.Command(['ZREM', MEMBER_KEYS.gateways, gw])) !== 1) continue; // another orchestrator has it
      const rooms = await this.Conn.Command(['SMEMBERS', channels.gatewayRooms(gw)]);
      let n = 0;
      for (const id of Array.isArray(rooms) ? rooms : []) {
        if (typeof id !== 'string') continue;
        await this.Reap(id, gw).catch(() => undefined);
        n++;
      }
      await this.Conn.Command(['DEL', channels.gatewayRooms(gw)]).catch(() => undefined);
      this.Metrics?.GatewaysReaped.inc();
      log('warn', 'cluster.gateway_reaped', { gateway: gw, rooms: n });
    }
  }
}

/** Flag overrides from the `jam:flags` hash. */
export class RedisFlagSource implements FlagSource {
  private readonly Conn: RedisConnection;
  constructor(conn: RedisConnection) {
    this.Conn = conn;
  }

  async Read(): Promise<Record<string, string>> {
    const r = await this.Conn.Command(['HGETALL', 'jam:flags']);
    const out: Record<string, string> = Object.create(null) as Record<string, string>;
    if (Array.isArray(r)) for (let i = 0; i + 1 < r.length; i += 2) if (typeof r[i] === 'string' && typeof r[i + 1] === 'string') out[r[i] as string] = r[i + 1] as string;
    return out;
  }
}

/** The stream the persistence worker reads. */
export const SUMMARY_STREAM = 'jam:summaries';

/** End-of-room summaries to a Redis stream, buffered locally while Redis is down. */
export class RedisSummarySink implements SummarySink {
  private readonly Conn: RedisConnection;
  private readonly Buffer: WriteAheadBuffer<RoomSummary>;

  constructor(conn: RedisConnection, metrics: JamMetrics | null = null) {
    this.Conn = conn;
    this.Buffer = new WriteAheadBuffer<RoomSummary>({ name: 'summaries', maxEntries: 10000, maxAgeMs: 24 * 3600 * 1000, bCoalesce: true }, (_k, s) => this.Add(s), metrics);
    conn.on('ready', () => void this.Buffer.Replay());
  }

  private async Add(s: RoomSummary): Promise<void> {
    await this.Conn.Command(['XADD', SUMMARY_STREAM, 'MAXLEN', '~', 100000, '*', 'summary', JSON.stringify(s)]);
  }

  async Emit(summary: RoomSummary): Promise<void> {
    if (this.Buffer.Size === 0 && this.Conn.Ready) {
      try {
        await this.Add(summary);
        return;
      } catch {
        // fall through to the buffer
      }
    }
    this.Buffer.Push(summary.sessionId, summary);
  }
}
