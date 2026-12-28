/**
 * The persistence worker (11.3): reads end-of-room summaries from the `jam:summaries` Redis
 * stream with a consumer group (at-least-once: an entry is acknowledged only after its
 * transaction commits; the writer is idempotent, so redelivery is harmless), validates them as
 * untrusted data, and writes them to Postgres. Entries a crashed worker left pending are claimed
 * after a minute. A malformed entry is acknowledged and counted, never retried forever.
 */
import type { RedisConnection } from '../redis/RedisClient.ts';
import type { RespValue } from '../redis/Resp.ts';
import type { RoomSummary } from './Summary.ts';
import type { SummaryWriter } from './Postgres.ts';
import type { JamMetrics } from '../metrics/Metrics.ts';
import { SUMMARY_STREAM } from '../cluster/Coordination.ts';
import { REACTIONS } from '../orchestrator/Orchestrator.ts';
import { log } from '../util/log.ts';

export const SUMMARY_GROUP = 'jam-persist';

const ID22 = /^[A-Za-z0-9_-]{22}$/;
const VIDEO = /^[A-Za-z0-9_-]{11}$/;
const MAX_TIME = 8_640_000_000_000_000;
/** The CHECK on peak_participants and distinct_participants in db/migrations/0001_room_summaries.sql. */
export const MAX_PARTICIPANTS = 100_000;

function count(v: unknown, max = 10_000_000): v is number {
  return Number.isSafeInteger(v) && (v as number) >= 0 && (v as number) <= max;
}

function time(v: unknown): v is number {
  return Number.isSafeInteger(v) && (v as number) > 0 && (v as number) < MAX_TIME;
}

/** Strict shape check of a summary read from the stream; null if anything is off. */
export function parseSummary(text: string): RoomSummary | null {
  let o: unknown;
  try {
    o = JSON.parse(text);
  } catch {
    return null;
  }
  if (typeof o !== 'object' || o === null || Array.isArray(o)) return null;
  const s = o as Record<string, unknown>;
  const keys = ['v', 'sessionId', 'createdAtMs', 'closedAtMs', 'closeReason', 'peakParticipants', 'distinctParticipants', 'queueAdds', 'chatMessages', 'hostChanges', 'failovers', 'plays', 'reactions'];
  if (Object.keys(s).length !== keys.length || !keys.every((k) => Object.hasOwn(s, k))) return null;
  if (s['v'] !== 1 || typeof s['sessionId'] !== 'string' || !ID22.test(s['sessionId'])) return null;
  if (!time(s['createdAtMs']) || !time(s['closedAtMs']) || (s['closedAtMs'] as number) < (s['createdAtMs'] as number)) return null;
  if (s['closeReason'] !== 'expired' && s['closeReason'] !== 'shutdown') return null;
  // The participant counts match the table's CHECK (0..100,000, 0001_room_summaries.sql): a
  // value between that and the general cap failed in Postgres, was rethrown and stayed pending.
  for (const k of ['peakParticipants', 'distinctParticipants']) if (!count(s[k], MAX_PARTICIPANTS)) return null;
  for (const k of ['queueAdds', 'chatMessages', 'hostChanges', 'failovers']) if (!count(s[k])) return null;
  const plays = s['plays'];
  const reactions = s['reactions'];
  if (!Array.isArray(plays) || plays.length > 1000 || !Array.isArray(reactions) || reactions.length > 2000) return null;
  for (const p of plays) {
    if (typeof p !== 'object' || p === null || Object.keys(p).length !== 2) return null;
    const pr = p as Record<string, unknown>;
    if (typeof pr['videoId'] !== 'string' || !VIDEO.test(pr['videoId']) || !time(pr['atMs'])) return null;
  }
  const seen = new Set<string>();
  for (const r of reactions) {
    if (typeof r !== 'object' || r === null || Object.keys(r).length !== 3) return null;
    const rr = r as Record<string, unknown>;
    if (!time(rr['minuteMs']) || (rr['minuteMs'] as number) % 60000 !== 0) return null;
    if (typeof rr['emoji'] !== 'string' || !(REACTIONS as string[]).includes(rr['emoji'])) return null;
    if (!count(rr['count']) || rr['count'] === 0) return null;
    const key = `${rr['minuteMs']}|${rr['emoji']}`;
    if (seen.has(key)) return null;
    seen.add(key);
  }
  return s as unknown as RoomSummary;
}

/** [id, fields] entries of an XREADGROUP / XAUTOCLAIM reply. */
function entries(v: RespValue): Array<{ id: string; fields: string[] }> {
  const out: Array<{ id: string; fields: string[] }> = [];
  if (!Array.isArray(v)) return out;
  for (const e of v) {
    if (!Array.isArray(e) || typeof e[0] !== 'string' || !Array.isArray(e[1])) continue;
    out.push({ id: e[0], fields: e[1].filter((x): x is string => typeof x === 'string') });
  }
  return out;
}

/** Reads the stream, writes Postgres. */
export class PersistWorker {
  private readonly Conn: RedisConnection;
  private readonly Writer: SummaryWriter;
  private readonly Consumer: string;
  private readonly Metrics: JamMetrics | null;
  private bRunning = false;
  private Loop: Promise<void> | null = null;

  /** conn must have a command timeout above the 2 s BLOCK. */
  constructor(conn: RedisConnection, writer: SummaryWriter, consumer: string, metrics: JamMetrics | null = null) {
    this.Conn = conn;
    this.Writer = writer;
    this.Consumer = consumer;
    this.Metrics = metrics;
  }

  async Start(): Promise<void> {
    try {
      await this.Conn.Command(['XGROUP', 'CREATE', SUMMARY_STREAM, SUMMARY_GROUP, '0', 'MKSTREAM']);
    } catch (e) {
      if (!String(e).includes('BUSYGROUP')) throw e;
    }
    this.bRunning = true;
    this.Loop = this.Run();
  }

  async Stop(): Promise<void> {
    this.bRunning = false;
    await this.Loop;
  }

  /** One pass: claim stale pending entries, then read new ones. Returns how many were handled. */
  async Once(blockMs = 2000): Promise<number> {
    let n = 0;
    const claimed = await this.Conn.Command(['XAUTOCLAIM', SUMMARY_STREAM, SUMMARY_GROUP, this.Consumer, 60000, '0-0', 'COUNT', 50]);
    if (Array.isArray(claimed)) n += await this.Handle(entries(claimed[1] ?? []));
    // Our own pending entries first (a crash between write and ack), then new ones.
    for (const start of ['0', '>']) {
      const r = await this.Conn.Command(['XREADGROUP', 'GROUP', SUMMARY_GROUP, this.Consumer, 'COUNT', 50, ...(start === '>' ? ['BLOCK', blockMs] : []), 'STREAMS', SUMMARY_STREAM, start]);
      if (!Array.isArray(r)) continue;
      for (const stream of r) if (Array.isArray(stream) && Array.isArray(stream[1])) n += await this.Handle(entries(stream[1]));
    }
    await this.UpdateLag();
    return n;
  }

  private async Run(): Promise<void> {
    while (this.bRunning) {
      try {
        await this.Once();
      } catch (e) {
        log('warn', 'persist.loop_failed', { err: String(e).slice(0, 120) });
        await new Promise((r) => setTimeout(r, 1000));
      }
    }
  }

  private async Handle(list: Array<{ id: string; fields: string[] }>): Promise<number> {
    let n = 0;
    for (const e of list) {
      const i = e.fields.indexOf('summary');
      const s = i >= 0 && i % 2 === 0 ? parseSummary(e.fields[i + 1] ?? '') : null;
      if (!s) {
        this.Metrics?.SummariesWritten.inc({ result: 'invalid' });
        log('warn', 'persist.invalid_entry', { id: e.id });
      } else {
        try {
          await this.Writer.Write(s);
          this.Metrics?.SummariesWritten.inc({ result: 'ok' });
        } catch (err) {
          this.Metrics?.SummariesWritten.inc({ result: 'failed' });
          log('warn', 'persist.write_failed', { id: e.id, err: String(err).slice(0, 160) });
          throw err; // leave it pending; retried on the next pass
        }
      }
      await this.Conn.Command(['XACK', SUMMARY_STREAM, SUMMARY_GROUP, e.id]);
      n++;
    }
    return n;
  }

  private async UpdateLag(): Promise<void> {
    if (!this.Metrics) return;
    const p = await this.Conn.Command(['XPENDING', SUMMARY_STREAM, SUMMARY_GROUP]);
    const oldest = Array.isArray(p) && typeof p[1] === 'string' ? Number(p[1].split('-')[0]) : 0;
    this.Metrics.PersistLagSeconds.set(oldest > 0 ? Math.max(0, (Date.now() - oldest) / 1000) : 0);
  }
}
