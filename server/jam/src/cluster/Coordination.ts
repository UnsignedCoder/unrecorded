/**
 * The shared pieces stateless orchestrators need (11.1, ADR-0091):
 *
 * - RedisRoomLock: a per-room lease (`jam:{id}:lock`, SET NX PX, released by a compare-and-delete
 *   script) on top of the in-process FIFO, so a REST call on one orchestrator and a WebSocket
 *   command on another never interleave. If Redis is unreachable it degrades to the local lock
 *   (counted), which is safe as long as rooms keep their owner, the normal case.
 * - RedisTimers: the failover grace as members of `jam:timers` (score = due time); every
 *   orchestrator polls, and the one that claims it (a lease, ADR-0239) runs it and removes it when
 *   done, so a timer survives its creator, a failed save and a crash of the one running it.
 * - Reaper: finds gateways whose heartbeat expired and disconnects the participants they served.
 * - RedisFlagSource and RedisSummarySink.
 */
import type { RoomLock } from '../util/RoomLock.ts';
import { KeyedLock } from '../util/KeyedLock.ts';
import type { DueHandler, TimerService } from '../orchestrator/Timers.ts';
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

/**
 * Claims a due timer by moving its score to the end of a lease (ARGV: member, now, lease end).
 * Atomic, so exactly one orchestrator claims each due timer; if that one dies before it finishes,
 * the timer is due again when the lease ends and another claims it (ADR-0239).
 */
const CLAIM_SCRIPT =
  "local s = redis.call('zscore', KEYS[1], ARGV[1]) if s and tonumber(s) <= tonumber(ARGV[2]) then redis.call('zadd', KEYS[1], ARGV[3], ARGV[1]) return 1 end return 0";
/** Removes a finished timer only if it still holds our lease: a Schedule meanwhile wins (ARGV: member, lease end). */
const DONE_SCRIPT = "local s = redis.call('zscore', KEYS[1], ARGV[1]) if s and tonumber(s) == tonumber(ARGV[2]) then return redis.call('zrem', KEYS[1], ARGV[1]) end return 0";

/** A schedule or cancel not yet confirmed by Redis. */
type PendingTimerWrite = { op: 'add'; dueAtMs: number } | { op: 'rem' };

/** Tunables of RedisTimers. */
export interface RedisTimersOptions {
  pollMs: number;
  /** How long a claimed timer stays claimed before another orchestrator may run it again. */
  leaseMs: number;
  /** Unconfirmed writes kept for retry (the oldest is dropped past this). */
  pendingMax: number;
}

/**
 * Timers in a Redis sorted set, claimable by any orchestrator. Durable (ADR-0239): a Schedule or
 * Cancel that Redis didn't confirm is kept and re-sent on every poll until it lands (the newest
 * intent per timer wins); a due timer is claimed under a lease and removed only after its handler
 * finished, so a handler that failed, or an orchestrator that died mid-way, leaves it to fire again.
 */
export class RedisTimers implements TimerService {
  private readonly Conn: RedisConnection;
  private readonly Options: RedisTimersOptions;
  private Timer: NodeJS.Timeout | null = null;
  private OnDue: DueHandler | null = null;
  private bPolling = false;
  private readonly Pending = new Map<string, PendingTimerWrite>();
  /** Timers this process is running now (never claimed twice locally). */
  private readonly Running = new Set<string>();

  constructor(conn: RedisConnection, options: Partial<RedisTimersOptions> | number = {}) {
    this.Conn = conn;
    const o = typeof options === 'number' ? { pollMs: options } : options;
    this.Options = { pollMs: 50, leaseMs: 10000, pendingMax: 10000, ...o };
  }

  Start(onDue: DueHandler): void {
    this.OnDue = onDue;
    this.Timer = setInterval(() => void this.Poll(), this.Options.pollMs);
    this.Timer.unref();
  }

  Stop(): void {
    if (this.Timer) clearInterval(this.Timer);
    this.OnDue = null;
  }

  /** Writes not yet confirmed by Redis (tests, metrics). */
  get PendingWrites(): number {
    return this.Pending.size;
  }

  Schedule(kind: string, sessionId: string, delayMs: number): void {
    this.Write(`${kind}|${sessionId}`, { op: 'add', dueAtMs: Date.now() + delayMs });
  }

  Cancel(kind: string, sessionId: string): void {
    this.Write(`${kind}|${sessionId}`, { op: 'rem' });
  }

  /** Records the intent (replacing an older one for the same timer), then tries to apply it. */
  private Write(member: string, w: PendingTimerWrite): void {
    this.Pending.delete(member);
    this.Pending.set(member, w);
    while (this.Pending.size > this.Options.pendingMax) {
      const oldest = this.Pending.keys().next().value;
      if (oldest === undefined) break;
      this.Pending.delete(oldest);
      log('warn', 'timers.pending_dropped', {});
    }
    void this.Apply(member, w);
  }

  /** Sends one write; it leaves Pending only when Redis confirmed it and nothing newer replaced it. */
  private async Apply(member: string, w: PendingTimerWrite, bRetry = false): Promise<boolean> {
    try {
      await this.Conn.Command(w.op === 'add' ? ['ZADD', TIMERS_KEY, w.dueAtMs, member] : ['ZREM', TIMERS_KEY, member]);
      if (this.Pending.get(member) === w) this.Pending.delete(member);
      return true;
    } catch (e) {
      // Logged once per write; the poll's re-sends stay quiet.
      if (!bRetry && this.Pending.get(member) === w) log('warn', 'timers.write_deferred', { op: w.op, err: String(e).slice(0, 80) });
      return false;
    }
  }

  /** Re-sends unconfirmed writes in order; stops at the first failure (Redis is still out). */
  private async FlushPending(): Promise<void> {
    for (const [member, w] of [...this.Pending]) {
      // Checked right before sending: a newer write for this timer has been sent already.
      if (this.Pending.get(member) !== w) continue;
      if (!(await this.Apply(member, w, true))) return;
    }
  }

  private async Poll(): Promise<void> {
    if (this.bPolling || !this.Conn.Ready) return;
    this.bPolling = true;
    try {
      if (this.Pending.size > 0) await this.FlushPending();
      const now = Date.now();
      const due = await this.Conn.Command(['ZRANGEBYSCORE', TIMERS_KEY, '-inf', now, 'LIMIT', 0, 50]);
      if (!Array.isArray(due)) return;
      for (const member of due) {
        if (typeof member !== 'string' || this.Running.has(member)) continue;
        // A local write for it not yet in Redis is newer than what Redis holds: leave it.
        if (this.Pending.has(member)) continue;
        const leaseEnd = now + this.Options.leaseMs;
        if ((await this.Conn.Command(['EVAL', CLAIM_SCRIPT, 1, TIMERS_KEY, member, now, leaseEnd])) !== 1) continue;
        void this.Run(member, leaseEnd);
      }
    } catch {
      // next poll
    } finally {
      this.bPolling = false;
    }
  }

  /** Runs a claimed timer; done means removed, a failure leaves it to come due when the lease ends. */
  private async Run(member: string, leaseEnd: number): Promise<void> {
    const i = member.indexOf('|');
    const onDue = this.OnDue;
    if (i <= 0 || !onDue) {
      if (i <= 0) await this.Conn.Command(['ZREM', TIMERS_KEY, member]).catch(() => undefined); // malformed: never runnable
      return;
    }
    this.Running.add(member);
    try {
      await onDue({ kind: member.slice(0, i), sessionId: member.slice(i + 1) });
    } catch (e) {
      log('warn', 'timers.handler_failed', { kind: member.slice(0, i), err: String(e).slice(0, 80) });
      return; // retried after the lease
    } finally {
      this.Running.delete(member);
    }
    await this.Conn.Command(['EVAL', DONE_SCRIPT, 1, TIMERS_KEY, member, leaseEnd]).catch(() => undefined); // if lost: runs again, harmlessly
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
