/**
 * The Phase 11 StateStore: the doc §12.1 key layout in Redis (11.2), with the resilience rules of
 * 11.4 built in. Key layout (every room key carries the room id as a Redis Cluster hash tag, so a
 * room's keys always live on one shard; the write's MULTI also touches the untagged jam:join:* and
 * jam:rooms, so it is legal on Sentinel, which the deployment uses, but not on Cluster):
 *
 * | key                         | type       | holds                                          |
 * |-----------------------------|------------|------------------------------------------------|
 * | jam:{id}:meta               | hash       | scalar fields as JSON, `ver` (random per write)|
 * | jam:{id}:queue              | sorted set | queue items as JSON, score = position          |
 * | jam:{id}:participants       | set        | participant ids                                |
 * | jam:{id}:pdata              | hash       | participant id → record JSON (with its order)  |
 * | jam:{id}:joined             | hash       | participant id → first-join server time        |
 * | jam:{id}:rx                 | hash       | "minute|emoji" → count (the reaction rollup)   |
 * | jam:{id}:playhead           | string     | last host pulse, PX 2000                       |
 * | jam:{id}:closed             | string     | tombstone for an hour after close              |
 * | jam:join:{token}            | string     | join token → room id                           |
 * | jam:rooms                   | sorted set | room id, score = last activity (sweeper)       |
 * | jam:epoch                   | string     | random per Redis dataset (data-loss detection) |
 *
 * Every room key's TTL is refreshed on every write (idle TTL + 1 h, a safety net behind the FR-10
 * sweeper, which closes rooms properly). A write is one MULTI/EXEC touching only the parts whose
 * signature changed since the confirmed state; a write that would only move lastActivityMs by
 * less than 10 s is skipped (host pulses and reactions don't rewrite the room every second).
 * The local copy returned by GetRoom and Peek is the cached object itself (no clone, measured in
 * PERFORMANCE.md): it is only mutated by the holder of the room lock, and Invalidate() drops it if
 * that holder fails half way (or puts back our newest unreplayed write, if one is buffered).
 *
 * Resilience (ADR-0093): writes fail fast and fall into a coalescing write-ahead buffer replayed
 * in order on reconnect; reads fall back to the local copy when it is at most 3 s old (or holds
 * an unreplayed write of ours); a changed or missing `jam:epoch` after a reconnect means Redis lost
 * data, and the rooms this process still holds are reported for reconstruction.
 */
import type { PlayheadRecord, RoomRecord, StateStore } from './StateStore.ts';
import { STATS_REACTION_BUCKETS_MAX } from './StateStore.ts';
import { RedisConnection, RedisDownError, RedisTimeoutError } from '../redis/RedisClient.ts';
import type { RespArg, RespValue } from '../redis/Resp.ts';
import { WriteAheadBuffer } from '../redis/WriteAheadBuffer.ts';
import type { JamMetrics } from '../metrics/Metrics.ts';
import { randomId } from '../util/crypto.ts';
import { log } from '../util/log.ts';

/** Room key helpers (exported for tests and the chaos scripts). */
export const keys = {
  meta: (id: string): string => `jam:{${id}}:meta`,
  queue: (id: string): string => `jam:{${id}}:queue`,
  participants: (id: string): string => `jam:{${id}}:participants`,
  pdata: (id: string): string => `jam:{${id}}:pdata`,
  joined: (id: string): string => `jam:{${id}}:joined`,
  reactions: (id: string): string => `jam:{${id}}:rx`,
  playhead: (id: string): string => `jam:{${id}}:playhead`,
  closed: (id: string): string => `jam:{${id}}:closed`,
  join: (token: string): string => `jam:join:${token}`,
  rooms: 'jam:rooms',
  epoch: 'jam:epoch',
};

/** Meta-hash fields by write group: a group is rewritten when its signature changes. */
const GROUPS = {
  scalars: ['joinToken', 'name', 'createdAtMs', 'hostId', 'bHostClaimed', 'hostTokenHash', 'nowPlaying', 'playback', 'nextItem', 'nextMessage', 'seq', 'hostLostAtMs'],
  activity: ['lastActivityMs'],
  chat: ['chat'],
  denylist: ['denylist'],
  stats: ['stats'],
  firstJoined: ['firstJoined'],
  admitted: ['admitted'],
  appliedCommands: ['appliedCommands'],
} as const;
const META_FIELDS = Object.values(GROUPS).flat();
/** Meta fields added after Phase 11 shipped, with the value a record without them means. */
const LATER_FIELDS = { admitted: [] as unknown[], appliedCommands: [] as unknown[] } as const;

/** A write that only moves lastActivityMs by less than this is skipped. */
const ACTIVITY_SLACK_MS = 10000;

/** Cheap change detectors per write group (never the whole JSON of the big parts). */
type Sigs = Record<'scalars' | 'activity' | 'chat' | 'denylist' | 'stats' | 'firstJoined' | 'admitted' | 'appliedCommands' | 'queue' | 'participants', string>;

function sigsOf(r: RoomRecord): Sigs {
  const s = r.stats;
  return {
    scalars: JSON.stringify([r.joinToken, r.name, r.createdAtMs, r.hostId, r.bHostClaimed, r.hostTokenHash, r.nowPlaying?.item_id ?? null, r.playback, r.nextItem, r.nextMessage, r.seq, r.hostLostAtMs]),
    activity: String(r.lastActivityMs),
    chat: `${r.chat.length}|${r.chat.at(-1)?.message_id ?? ''}`,
    denylist: `${r.denylist.length}|${r.denylist.at(-1) ?? ''}`,
    stats: `${s.peakParticipants}|${s.queueAdds}|${s.chatMessages}|${s.hostChanges}|${s.failovers}|${s.plays.length}|${s.plays.at(-1)?.atMs ?? 0}|${s.reactions.length}`,
    firstJoined: `${r.firstJoined.length}|${r.firstJoined.at(-1)?.id ?? ''}|${r.firstJoined[0]?.id ?? ''}`,
    admitted: r.admitted.map((a) => `${a.id}:${a.joinTokenHash.slice(0, 8)}`).join(','),
    appliedCommands: `${r.appliedCommands.length}|${r.appliedCommands.at(-1)?.by ?? ''}|${r.appliedCommands.at(-1)?.id ?? ''}`,
    queue: r.queue.map((q) => q.item_id).join(','),
    participants: r.participants.map((p) => `${p.id}:${p.connId}:${p.tokenHash.slice(0, 12)}`).join(','),
  };
}

/** Tunables. */
export interface RedisStoreOptions {
  /** Room key TTL (refreshed on every write). */
  ttlMs: number;
  /** Oldest local copy served while Redis is unreachable (11.4.2). */
  staleMs: number;
  /** Local copies kept (LRU). */
  cacheMax: number;
  bufferMax: number;
  bufferMaxAgeMs: number;
}

/** What this process last knew about a room. */
interface CacheEntry {
  /** The newest copy (possibly mutated by the current lock holder, not yet written). */
  room: RoomRecord;
  /** Signatures of the state confirmed in Redis, or null if none is confirmed. */
  sigs: Sigs | null;
  /** The meta `ver` that matches `sigs`, or null. */
  ver: string | null;
  /** lastActivityMs as last written to Redis. */
  writtenActivityMs: number;
  /** performance.now() of the last successful read or write. */
  syncedAt: number;
}

type BufferedWrite = { op: 'put'; room: RoomRecord } | { op: 'delete'; room: RoomRecord | null };

function isOutage(e: unknown): boolean {
  return e instanceof RedisDownError || e instanceof RedisTimeoutError;
}

function str(v: RespValue | undefined): string | null {
  return typeof v === 'string' ? v : null;
}

/** Pairs a flat HGETALL reply into a Map. */
function pairs(v: RespValue | undefined): Map<string, string> {
  const m = new Map<string, string>();
  if (!Array.isArray(v)) return m;
  for (let i = 0; i + 1 < v.length; i += 2) {
    const k = v[i];
    const val = v[i + 1];
    if (typeof k === 'string' && typeof val === 'string') m.set(k, val);
  }
  return m;
}

/** The Redis StateStore. */
export class RedisStateStore implements StateStore {
  readonly bCanLoseData = true;
  private readonly Conn: RedisConnection;
  private readonly Options: RedisStoreOptions;
  private readonly Metrics: JamMetrics | null;
  private readonly Cache = new Map<string, CacheEntry>();
  private readonly Buffer: WriteAheadBuffer<BufferedWrite>;
  private LossHandler: ((ids: string[]) => void) | null = null;
  private Epoch: string | null = null;

  constructor(conn: RedisConnection, options: Partial<RedisStoreOptions> = {}, metrics: JamMetrics | null = null) {
    this.Conn = conn;
    this.Options = { ttlMs: 25 * 3600 * 1000, staleMs: 3000, cacheMax: 5000, bufferMax: 20000, bufferMaxAgeMs: 60000, ...options };
    this.Metrics = metrics;
    this.Buffer = new WriteAheadBuffer<BufferedWrite>(
      { name: 'state', maxEntries: this.Options.bufferMax, maxAgeMs: this.Options.bufferMaxAgeMs, bCoalesce: true },
      (_key, w) => (w.op === 'put' ? this.WriteAll(w.room) : this.DeleteNow(w.room)),
      metrics,
    );
    conn.on('ready', () => void this.OnReady());
  }

  /** Checks the dataset epoch, then replays the buffer. Called on every (re)connect. */
  private async OnReady(): Promise<void> {
    try {
      let epoch = str(await this.Conn.Command(['GET', keys.epoch]));
      if (epoch === null) {
        await this.Conn.Command(['SET', keys.epoch, randomId(), 'NX']);
        epoch = str(await this.Conn.Command(['GET', keys.epoch]));
      }
      const bLost = this.Epoch !== null && epoch !== this.Epoch;
      this.Epoch = epoch;
      if (bLost) for (const c of this.Cache.values()) c.sigs = c.ver = null;
      await this.Buffer.Replay();
      if (bLost) {
        const ids = [...this.Cache.keys()];
        log('warn', 'store.data_loss', { rooms: ids.length });
        if (ids.length > 0) this.LossHandler?.(ids);
      }
    } catch (e) {
      log('warn', 'store.ready_check_failed', { err: String(e).slice(0, 120) });
    }
  }

  OnDataLoss(handler: (sessionIds: string[]) => void): void {
    this.LossHandler = handler;
  }

  /** Entries waiting in the write-ahead buffer (tests, metrics). */
  BufferedWrites(): number {
    return this.Buffer.Size;
  }

  /** Replays the buffer now (tests). */
  FlushBuffer(): Promise<boolean> {
    return this.Buffer.Replay();
  }

  /**
   * Forgets the local copy (its holder failed half way through a change). With a write of ours
   * still buffered, the cache must keep answering reads (read-your-writes), but the cached object
   * is the one the failed holder changed: put back a copy of the buffered write instead.
   */
  Invalidate(sessionId: string): void {
    const pending = this.Buffer.Newest(sessionId);
    if (!pending || pending.op === 'delete' || !pending.room) {
      this.Cache.delete(sessionId);
      return;
    }
    const c = this.Cache.get(sessionId);
    if (c) c.room = structuredClone(pending.room);
  }

  private Remember(room: RoomRecord, ver: string | null, sigs: Sigs | null): void {
    const prev = this.Cache.get(room.sessionId);
    this.Cache.delete(room.sessionId);
    this.Cache.set(room.sessionId, {
      room,
      ver,
      sigs,
      writtenActivityMs: sigs ? room.lastActivityMs : prev?.writtenActivityMs ?? 0,
      syncedAt: performance.now(),
    });
    while (this.Cache.size > this.Options.cacheMax) {
      const oldest = this.Cache.keys().next().value;
      if (oldest === undefined || this.Buffer.Has(oldest)) break;
      this.Cache.delete(oldest);
    }
  }

  private async Timed<T>(fn: () => Promise<T>): Promise<T> {
    const t0 = performance.now();
    try {
      return await fn();
    } catch (e) {
      this.Metrics?.RedisErrors.inc({ conn: 'store', kind: e instanceof RedisTimeoutError ? 'timeout' : e instanceof RedisDownError ? 'down' : 'reply' });
      throw e;
    } finally {
      this.Metrics?.RedisSeconds.observe({ conn: 'store' }, (performance.now() - t0) / 1000);
    }
  }

  async GetRoom(sessionId: string): Promise<RoomRecord | null> {
    const cached = this.Cache.get(sessionId);
    // Read-your-writes: our own unreplayed write is newer than anything in Redis.
    if (cached && this.Buffer.Has(sessionId)) return cached.room;
    try {
      const ver = str(await this.Timed(() => this.Conn.Command(['HGET', keys.meta(sessionId), 'ver'])));
      if (ver === null) {
        // Gone from Redis. Keep the copy for a rebuild, but never diff a later write against it.
        if (cached) cached.sigs = cached.ver = null;
        return null;
      }
      if (cached && cached.ver === ver) {
        cached.syncedAt = performance.now();
        return cached.room;
      }
      const read = await this.ReadAll(sessionId);
      if (!read) return null;
      this.Remember(read.room, read.ver, sigsOf(read.room));
      return read.room;
    } catch (e) {
      if (!isOutage(e)) throw e;
      if (cached && performance.now() - cached.syncedAt <= this.Options.staleMs) {
        this.Metrics?.StaleReads.inc();
        return cached.room;
      }
      throw e;
    }
  }

  private async ReadAll(id: string): Promise<{ room: RoomRecord; ver: string } | null> {
    const [meta, queue, pdata] = await this.Timed(() => this.Conn.Pipeline([
      ['HGETALL', keys.meta(id)],
      ['ZRANGE', keys.queue(id), 0, -1],
      ['HGETALL', keys.pdata(id)],
    ]));
    const m = pairs(meta);
    const ver = m.get('ver');
    if (!ver) return null;
    const r: Record<string, unknown> = { sessionId: id };
    for (const f of META_FIELDS) {
      const raw = m.get(f);
      if (raw === undefined && f in LATER_FIELDS) {
        // Written by a version before the field existed (rolling upgrade): its empty value.
        r[f] = structuredClone(LATER_FIELDS[f as keyof typeof LATER_FIELDS]);
        continue;
      }
      if (raw === undefined) throw new Error(`room ${id} meta lacks ${f}`);
      r[f] = JSON.parse(raw);
    }
    r['queue'] = Array.isArray(queue) ? queue.filter((q): q is string => typeof q === 'string').map((q) => JSON.parse(q)) : [];
    const ps = [...pairs(pdata).values()].map((v) => JSON.parse(v) as { ord: number; rec: unknown }).sort((a, b) => a.ord - b.ord);
    r['participants'] = ps.map((p) => p.rec);
    return { room: r as unknown as RoomRecord, ver };
  }

  async PutRoom(room: RoomRecord): Promise<void> {
    const prev = this.Cache.get(room.sessionId);
    if (this.Buffer.Size > 0 || !this.Conn.Ready) {
      this.Buffered(room);
      return;
    }
    const next = sigsOf(room);
    const base = prev && prev.ver ? prev.sigs : null;
    if (base && prev) {
      const changed = (Object.keys(next) as Array<keyof Sigs>).filter((k) => next[k] !== base[k]);
      if (changed.length === 0 || (changed.length === 1 && changed[0] === 'activity' && Math.abs(room.lastActivityMs - prev.writtenActivityMs) < ACTIVITY_SLACK_MS)) {
        // Nothing worth a write: the copy is still the state in Redis (activity within 10 s).
        prev.room = room;
        return;
      }
    }
    const ver = randomId();
    try {
      await this.Timed(() => this.Conn.Transaction(this.WriteCommands(room, base, next, ver)));
      this.Remember(room, ver, next);
    } catch (e) {
      if (!isOutage(e)) throw e;
      this.Buffered(room);
    }
  }

  private Buffered(room: RoomRecord): void {
    const prev = this.Cache.get(room.sessionId);
    this.Remember(room, null, null);
    if (prev) this.Cache.get(room.sessionId)!.writtenActivityMs = prev.writtenActivityMs;
    this.Buffer.Push(room.sessionId, { op: 'put', room: structuredClone(room) });
    if (this.Conn.Ready) void this.Buffer.Replay();
  }

  /** A full write (replay, or no confirmed base to diff against). */
  private async WriteAll(room: RoomRecord): Promise<void> {
    const ver = randomId();
    const sigs = sigsOf(room);
    await this.Timed(() => this.Conn.Transaction(this.WriteCommands(room, null, sigs, ver)));
    const c = this.Cache.get(room.sessionId);
    // Only confirm the cache if nothing newer was buffered meanwhile.
    if (c && !this.Buffer.Has(room.sessionId)) {
      c.ver = ver;
      c.sigs = sigs;
      c.writtenActivityMs = room.lastActivityMs;
      c.syncedAt = performance.now();
    }
  }

  /** MULTI body for a write; base is the confirmed state's signatures (null = write everything). */
  private WriteCommands(room: RoomRecord, base: Sigs | null, next: Sigs, ver: string): RespArg[][] {
    const id = room.sessionId;
    const ttl = this.Options.ttlMs;
    const cmds: RespArg[][] = [];
    const rec = room as unknown as Record<string, unknown>;
    const meta: RespArg[] = ['HSET', keys.meta(id), 'ver', ver, 'lastActivityMs', String(room.lastActivityMs)];
    for (const [group, fields] of Object.entries(GROUPS) as Array<[keyof typeof GROUPS, readonly string[]]>) {
      if (group === 'activity' || (base && base[group] === next[group])) continue;
      for (const f of fields) meta.push(f, JSON.stringify(rec[f] ?? null));
    }
    cmds.push(meta);
    if (!base || base.queue !== next.queue) {
      cmds.push(['DEL', keys.queue(id)]);
      if (room.queue.length > 0) {
        const z: RespArg[] = ['ZADD', keys.queue(id)];
        room.queue.forEach((q, i) => z.push(i, JSON.stringify(q)));
        cmds.push(z);
      }
    }
    if (!base || base.participants !== next.participants) {
      cmds.push(['DEL', keys.participants(id), keys.pdata(id)]);
      if (room.participants.length > 0) {
        cmds.push(['SADD', keys.participants(id), ...room.participants.map((p) => p.id)]);
        const h: RespArg[] = ['HSET', keys.pdata(id)];
        room.participants.forEach((p, ord) => h.push(p.id, JSON.stringify({ ord, rec: p })));
        cmds.push(h);
      }
    }
    if (!base || base.firstJoined !== next.firstJoined) {
      cmds.push(['DEL', keys.joined(id)]);
      if (room.firstJoined.length > 0) {
        const h: RespArg[] = ['HSET', keys.joined(id)];
        for (const f of room.firstJoined) h.push(f.id, f.atMs);
        cmds.push(h);
      }
    }
    const prevToken = base ? (JSON.parse(base.scalars) as unknown[])[0] : null;
    if (typeof prevToken === 'string' && prevToken !== room.joinToken) cmds.push(['DEL', keys.join(prevToken)]);
    cmds.push(['SET', keys.join(room.joinToken), id, 'PX', ttl]);
    for (const k of [keys.meta(id), keys.queue(id), keys.participants(id), keys.pdata(id), keys.joined(id)]) cmds.push(['PEXPIRE', k, ttl]);
    cmds.push(['ZADD', keys.rooms, room.lastActivityMs, id]);
    return cmds;
  }

  async DeleteRoom(sessionId: string): Promise<void> {
    const c = this.Cache.get(sessionId);
    const room = c ? c.room : await this.GetRoom(sessionId).catch(() => null);
    this.Cache.delete(sessionId);
    if (this.Buffer.Size > 0 || !this.Conn.Ready) {
      this.Buffer.Push(sessionId, { op: 'delete', room });
      return;
    }
    try {
      await this.DeleteNow(room ?? ({ sessionId } as RoomRecord));
    } catch (e) {
      if (!isOutage(e)) throw e;
      this.Buffer.Push(sessionId, { op: 'delete', room });
    }
  }

  private async DeleteNow(room: RoomRecord | null): Promise<void> {
    if (!room) return;
    const id = room.sessionId;
    const cmds: RespArg[][] = [
      ['DEL', keys.meta(id), keys.queue(id), keys.participants(id), keys.pdata(id), keys.joined(id), keys.reactions(id), keys.playhead(id)],
      ['ZREM', keys.rooms, id],
      ['SET', keys.closed(id), '1', 'EX', 3600],
    ];
    if (room.joinToken) cmds.push(['DEL', keys.join(room.joinToken)]);
    await this.Timed(() => this.Conn.Transaction(cmds));
  }

  /** The reaction rollup lives in its own hash (HINCRBY), not in the room record. */
  async AddReaction(sessionId: string, minuteMs: number, emoji: string): Promise<void> {
    await this.Conn.Pipeline([
      ['HINCRBY', keys.reactions(sessionId), `${minuteMs}|${emoji}`, 1],
      ['PEXPIRE', keys.reactions(sessionId), this.Options.ttlMs],
    ]);
  }

  async ReadReactions(sessionId: string): Promise<Array<{ minuteMs: number; emoji: string; count: number }>> {
    const out: Array<{ minuteMs: number; emoji: string; count: number }> = [];
    for (const [k, v] of pairs(await this.Conn.Command(['HGETALL', keys.reactions(sessionId)]))) {
      const i = k.indexOf('|');
      const minuteMs = Number(k.slice(0, i));
      const count = Number(v);
      if (i > 0 && Number.isSafeInteger(minuteMs) && Number.isSafeInteger(count) && count > 0) out.push({ minuteMs, emoji: k.slice(i + 1), count });
    }
    return out.sort((a, b) => a.minuteMs - b.minuteMs).slice(-STATS_REACTION_BUCKETS_MAX);
  }

  async FindRoomByJoinToken(joinToken: string): Promise<string | null> {
    try {
      return str(await this.Timed(() => this.Conn.Command(['GET', keys.join(joinToken)])));
    } catch (e) {
      if (!isOutage(e)) throw e;
      for (const c of this.Cache.values()) if (c.room.joinToken === joinToken) return c.room.sessionId;
      throw e;
    }
  }

  async ListRoomIds(): Promise<string[]> {
    const r = await this.Timed(() => this.Conn.Command(['ZRANGE', keys.rooms, 0, -1]));
    return Array.isArray(r) ? r.filter((x): x is string => typeof x === 'string') : [];
  }

  async ListIdleRoomIds(cutoffMs: number): Promise<string[]> {
    const r = await this.Timed(() => this.Conn.Command(['ZRANGEBYSCORE', keys.rooms, '-inf', cutoffMs, 'LIMIT', 0, 1000]));
    return Array.isArray(r) ? r.filter((x): x is string => typeof x === 'string') : [];
  }

  async CountRooms(): Promise<number> {
    const r = await this.Timed(() => this.Conn.Command(['ZCARD', keys.rooms]));
    return typeof r === 'number' ? r : 0;
  }

  async WasClosed(sessionId: string): Promise<boolean> {
    try {
      return (await this.Conn.Command(['EXISTS', keys.closed(sessionId)])) === 1;
    } catch {
      return false;
    }
  }

  Peek(sessionId: string, maxAgeMs: number): RoomRecord | null {
    const c = this.Cache.get(sessionId);
    if (!c || c.ver === null || performance.now() - c.syncedAt > maxAgeMs) return null;
    return c.room;
  }

  LocalCopy(sessionId: string): RoomRecord | null {
    const c = this.Cache.get(sessionId);
    return c ? structuredClone(c.room) : null;
  }

  async SetPlayhead(sessionId: string, playhead: PlayheadRecord): Promise<void> {
    // Ephemeral by design (2 s TTL): never buffered; a lost pulse is replaced by the next.
    await this.Conn.Command(['SET', keys.playhead(sessionId), JSON.stringify(playhead), 'PX', 2000]).catch(() => undefined);
  }

  async GetPlayhead(sessionId: string): Promise<PlayheadRecord | null> {
    const v = str(await this.Conn.Command(['GET', keys.playhead(sessionId)]));
    return v ? (JSON.parse(v) as PlayheadRecord) : null;
  }
}
