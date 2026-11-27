/**
 * Who is alive (11.1). Orchestrators and gateways each heartbeat into a sorted set
 * (`jam:orchestrators`, `jam:gateways`; score = expiry time). Gateways pick the orchestrator that
 * owns a room by rendezvous hashing over the live orchestrators, so all of a room's commands
 * land on one instance in order, and only about 1/n of the rooms move when one joins or leaves
 * (ADR-0091). Orchestrators use the gateway set to find gateways that died without saying so.
 */
import { createHash } from 'node:crypto';
import type { RedisConnection } from '../redis/RedisClient.ts';

/** Sorted-set keys. */
export const MEMBER_KEYS = { orchestrators: 'jam:orchestrators', gateways: 'jam:gateways' } as const;

/** Rendezvous (highest random weight) owner of key among members. */
export function rendezvous(key: string, members: readonly string[]): string | null {
  let best: string | null = null;
  let bestScore = '';
  for (const m of members) {
    const score = createHash('sha1').update(`${m}\n${key}`).digest('hex');
    if (best === null || score > bestScore) {
      best = m;
      bestScore = score;
    }
  }
  return best;
}

/** Heartbeats one instance into a member set. */
export class Heartbeat {
  private readonly Conn: RedisConnection;
  private readonly Key: string;
  private readonly Id: string;
  private readonly TtlMs: number;
  private Timer: NodeJS.Timeout | null = null;

  constructor(conn: RedisConnection, key: string, id: string, ttlMs = 10000) {
    this.Conn = conn;
    this.Key = key;
    this.Id = id;
    this.TtlMs = ttlMs;
  }

  /** Registers now and every ttl/3. */
  async Start(): Promise<void> {
    await this.Beat();
    this.Timer = setInterval(() => void this.Beat().catch(() => undefined), Math.max(200, Math.floor(this.TtlMs / 3)));
    this.Timer.unref();
  }

  private async Beat(): Promise<void> {
    await this.Conn.Command(['ZADD', this.Key, Date.now() + this.TtlMs, this.Id]);
  }

  /** Stops beating without leaving the set (a crash, for tests and chaos). */
  Halt(): void {
    if (this.Timer) clearInterval(this.Timer);
  }

  /** Leaves the set (clean shutdown). */
  async Stop(): Promise<void> {
    if (this.Timer) clearInterval(this.Timer);
    await this.Conn.Command(['ZREM', this.Key, this.Id]).catch(() => undefined);
  }
}

/** A polled view of the live members of a set. */
export class LiveMembers {
  private readonly Conn: RedisConnection;
  private readonly Key: string;
  private readonly PollMs: number;
  private Members: string[] = [];
  private readonly Excluded = new Map<string, number>();
  private readonly Owners = new Map<string, string | null>();
  private Timer: NodeJS.Timeout | null = null;

  constructor(conn: RedisConnection, key: string, pollMs = 500) {
    this.Conn = conn;
    this.Key = key;
    this.PollMs = pollMs;
  }

  async Start(): Promise<void> {
    await this.Refresh().catch(() => undefined);
    this.Timer = setInterval(() => void this.Refresh().catch(() => undefined), this.PollMs);
    this.Timer.unref();
  }

  Stop(): void {
    if (this.Timer) clearInterval(this.Timer);
  }

  /** Re-reads the set now. */
  async Refresh(): Promise<void> {
    const r = await this.Conn.Command(['ZRANGEBYSCORE', this.Key, Date.now(), '+inf']);
    const now = Date.now();
    for (const [id, until] of this.Excluded) if (until < now) this.Excluded.delete(id);
    const next = (Array.isArray(r) ? r.filter((x): x is string => typeof x === 'string') : []).filter((id) => !this.Excluded.has(id)).sort();
    if (next.join(',') !== this.Members.join(',')) {
      this.Members = next;
      this.Owners.clear();
    }
  }

  /** Current members. */
  List(): readonly string[] {
    return this.Members;
  }

  /** The rendezvous owner of a room, or null if nobody is alive. */
  OwnerOf(sessionId: string): string | null {
    let o = this.Owners.get(sessionId);
    if (o === undefined) {
      o = rendezvous(sessionId, this.Members);
      if (this.Owners.size > 50000) this.Owners.clear();
      this.Owners.set(sessionId, o);
    }
    return o;
  }

  /** Treats an instance as dead for a few seconds (it received nothing we sent). */
  MarkDead(id: string): void {
    this.Excluded.set(id, Date.now() + 3000);
    this.Members = this.Members.filter((m) => m !== id);
    this.Owners.clear();
  }
}
