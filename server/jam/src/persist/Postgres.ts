/**
 * Postgres access for the persistence worker and the migration runner (11.3), through postgres.js
 * (ADR-0094). Every query is a tagged template: values travel as bind parameters, never as SQL
 * text. The one exception is migrate.ts running our own migration files (`unsafe` on a file we
 * ship, never on input); a source-hygiene test keeps `unsafe` out of everything else.
 */
import postgres from 'postgres';
import type { RoomSummary } from './Summary.ts';
import { secretFromEnv } from '../redis/RedisClient.ts';

/** A postgres.js client. */
export type Sql = ReturnType<typeof postgres>;

/** Connection settings for one role. */
export interface PgOptions {
  host: string;
  port: number;
  database: string;
  username: string;
  password: string;
  /** require (verify the server certificate) in production; false only on a private dev network. */
  ssl: false | 'require' | 'verify-full';
  max?: number;
}

/** Opens a pool. Notices are dropped (they can echo values); statement timeouts are per role. */
export function connectPg(o: PgOptions): Sql {
  return postgres({
    host: o.host,
    port: o.port,
    database: o.database,
    username: o.username,
    password: o.password,
    ssl: o.ssl === false ? false : o.ssl === 'require' ? 'require' : 'verify-full',
    max: o.max ?? 4,
    connect_timeout: 5,
    idle_timeout: 60,
    max_lifetime: 30 * 60,
    onnotice: () => undefined,
    connection: { application_name: `unrecorded-jam-${o.username}` },
  });
}

/** Settings for a role from JAM_PG_* (password from JAM_PG_<ROLE>_PASSWORD or its _FILE). */
export async function pgOptionsFromEnv(role: 'migrator' | 'writer' | 'reader'): Promise<PgOptions> {
  const password = await secretFromEnv(`JAM_PG_${role.toUpperCase()}_PASSWORD`);
  if (!password) throw new Error(`JAM_PG_${role.toUpperCase()}_PASSWORD (or _FILE) is required`);
  const ssl = process.env['JAM_PG_SSL'] ?? 'verify-full';
  if (ssl !== 'off' && ssl !== 'require' && ssl !== 'verify-full') throw new Error('JAM_PG_SSL must be off, require or verify-full');
  return {
    host: process.env['JAM_PG_HOST'] || '127.0.0.1',
    port: Number(process.env['JAM_PG_PORT'] || 5432),
    database: process.env['JAM_PG_DATABASE'] || 'jam',
    username: `jam_${role}`,
    password,
    ssl: ssl === 'off' ? false : ssl,
  };
}

/** Where the worker writes summaries. */
export interface SummaryWriter {
  /** Idempotent: writing the same summary twice changes nothing. */
  Write(s: RoomSummary): Promise<void>;
}

/** The Postgres writer: one transaction per summary, ON CONFLICT DO NOTHING for redelivery. */
export class PgSummaryWriter implements SummaryWriter {
  private readonly Sql: Sql;
  private PartitionsCheckedMonth = '';

  constructor(sql: Sql) {
    this.Sql = sql;
  }

  async Write(s: RoomSummary): Promise<void> {
    const month = new Date().toISOString().slice(0, 7);
    if (month !== this.PartitionsCheckedMonth) {
      await this.Sql`select jam.ensure_partitions(3)`;
      this.PartitionsCheckedMonth = month;
    }
    const reactionsTotal = s.reactions.reduce((n, r) => n + r.count, 0);
    await this.Sql.begin(async (tx) => {
      await tx`
        insert into jam.room_summary (session_id, created_at, closed_at, close_reason, peak_participants, distinct_participants,
          queue_adds, chat_messages, host_changes, failovers, tracks_played, reactions_total)
        values (${s.sessionId}, ${new Date(s.createdAtMs)}, ${new Date(s.closedAtMs)}, ${s.closeReason}, ${s.peakParticipants},
          ${s.distinctParticipants}, ${s.queueAdds}, ${s.chatMessages}, ${s.hostChanges}, ${s.failovers}, ${s.plays.length}, ${reactionsTotal})
        on conflict do nothing`;
      if (s.plays.length > 0) {
        const rows = s.plays.map((p, i) => ({ session_id: s.sessionId, position: i, video_id: p.videoId, played_at: new Date(p.atMs) }));
        await tx`insert into jam.track_play ${tx(rows, 'session_id', 'position', 'video_id', 'played_at')} on conflict do nothing`;
      }
      if (s.reactions.length > 0) {
        const rows = s.reactions.map((r) => ({ session_id: s.sessionId, minute: new Date(r.minuteMs), emoji: r.emoji, count: r.count }));
        await tx`insert into jam.reaction_rollup ${tx(rows, 'session_id', 'minute', 'emoji', 'count')} on conflict do nothing`;
      }
    });
  }
}
