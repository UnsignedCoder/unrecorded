/**
 * 11.3 against a real Postgres (the pinned image, initialised by db/init/00-roles.sh) and Redis:
 * migrations, least-privilege roles, monthly partitions, and the worker end to end. Skipped
 * without JAM_TEST_PG (npm run test:split starts one).
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { mkdtempSync, writeFileSync, copyFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { connectPg, PgSummaryWriter, type Sql } from '../../src/persist/Postgres.ts';
import { loadMigrations, migrate, MIGRATIONS_DIR } from '../../src/persist/migrate.ts';
import { MAX_PARTICIPANTS, PersistWorker, parseSummary, SUMMARY_GROUP } from '../../src/persist/Worker.ts';
import { RedisSummarySink, SUMMARY_STREAM } from '../../src/cluster/Coordination.ts';
import { RedisConnection } from '../../src/redis/RedisClient.ts';
import type { RoomSummary } from '../../src/persist/Summary.ts';
import { testRedis } from './topology.ts';

const pgAddr = process.env['JAM_TEST_PG'];
const redis = testRedis();
const SKIP = { skip: pgAddr && redis ? false : 'needs JAM_TEST_PG and JAM_TEST_REDIS (npm run test:split)' };

function as(role: 'migrator' | 'writer' | 'reader'): Sql {
  const [host, port] = pgAddr!.split(':');
  return connectPg({ host: host!, port: Number(port), database: 'jam', username: `jam_${role}`, password: process.env[`JAM_TEST_PG_${role.toUpperCase()}_PASSWORD`]!, ssl: false, max: 2 });
}

function summary(id: string, closedAtMs = Date.now()): RoomSummary {
  const minute = Math.floor(closedAtMs / 60000) * 60000;
  return {
    v: 1, sessionId: id, createdAtMs: closedAtMs - 3600_000, closedAtMs, closeReason: 'expired',
    peakParticipants: 7, distinctParticipants: 9, queueAdds: 12, chatMessages: 30, hostChanges: 2, failovers: 1,
    plays: [{ videoId: 'abcdefghijk', atMs: closedAtMs - 600_000 }, { videoId: 'bcdefghijkl', atMs: closedAtMs - 300_000 }],
    reactions: [{ minuteMs: minute, emoji: '🔥', count: 5 }, { minuteMs: minute, emoji: '🎉', count: 2 }],
  };
}

test('11.3 migrations: apply once, re-run is a no-op, an edited applied file is refused', SKIP, async () => {
  const sql = as('migrator');
  try {
    const first = await migrate(sql);
    const again = await migrate(sql);
    assert.deepEqual(again, []);
    assert.ok(first.length === 0 || first[0] === 1);
    const dir = mkdtempSync(join(tmpdir(), 'jam-mig-'));
    for (const m of loadMigrations()) copyFileSync(join(MIGRATIONS_DIR, `${String(m.version).padStart(4, '0')}_${m.name}.sql`), join(dir, `${String(m.version).padStart(4, '0')}_${m.name}.sql`));
    writeFileSync(join(dir, '0001_room_summaries.sql'), '-- edited\nselect 1;\n');
    await assert.rejects(migrate(sql, loadMigrations(dir)), /changed after it was applied/);
    const parts = await sql`select count(*)::int as n from pg_class c join pg_namespace n on n.oid = c.relnamespace where n.nspname = 'jam' and c.relname ~ '_[0-9]{4}_[0-9]{2}$'`;
    assert.ok(parts[0]!['n'] >= 15, `monthly partitions exist (${parts[0]!['n']})`);
  } finally {
    await sql.end();
  }
});

test('11.3 roles: the writer only inserts, the reader only reads, nobody else creates objects', SKIP, async () => {
  const m = as('migrator');
  await migrate(m);
  await m.end();
  const w = as('writer');
  const r = as('reader');
  try {
    await new PgSummaryWriter(w).Write(summary('rolesrolesrolesroles01'));
    await assert.rejects(w`select * from jam.room_summary`, /permission denied/);
    await assert.rejects(w`delete from jam.room_summary`, /permission denied/);
    await assert.rejects(w`create table jam.evil (x int)`, /permission denied/);
    await assert.rejects(w`create table public.evil (x int)`, /permission denied/);
    await assert.rejects(w`select jam.drop_partitions_before(1)`, /permission denied/);
    const rows = await r`select peak_participants, tracks_played, reactions_total from jam.room_summary where session_id = ${'rolesrolesrolesroles01'}`;
    assert.deepEqual(rows.map((x) => ({ ...x })), [{ peak_participants: 7, tracks_played: 2, reactions_total: 7 }]);
    await assert.rejects(r`insert into jam.room_summary (session_id) values ('x')`, /permission denied/);
  } finally {
    await w.end();
    await r.end();
  }
});

test('11.3 worker: summaries flow from the orchestrator sink through the stream into monthly partitions, exactly once', SKIP, async () => {
  const m = as('migrator');
  await migrate(m);
  await m.end();
  const conn = new RedisConnection({ ...redis!, name: 'test-persist', commandTimeoutMs: 5000 });
  await conn.Open();
  const w = as('writer');
  const r = as('reader');
  try {
    await conn.Command(['DEL', SUMMARY_STREAM]);
    const sink = new RedisSummarySink(conn);
    const ids = ['streamstreamstream0001', 'streamstreamstream0002'];
    const first = summary(ids[0]!);
    await sink.Emit(first);
    await sink.Emit(summary(ids[1]!));
    // A poisoned entry (untrusted data in a shared stream) is acknowledged, not written or retried.
    await conn.Command(['XADD', SUMMARY_STREAM, '*', 'summary', JSON.stringify({ ...summary('poisonpoisonpoison0001'), sessionId: "x'; drop table jam.room_summary; --" })]);
    const worker = new PersistWorker(conn, new PgSummaryWriter(w), 'test-consumer');
    await worker.Start();
    const got = await (async () => {
      for (let i = 0; i < 50; i++) {
        const rows = await r`select session_id, tableoid::regclass::text as part from jam.room_summary where session_id in ${r(ids)}`;
        if (rows.length === 2) return rows;
        await new Promise((res) => setTimeout(res, 100));
      }
      return [];
    })();
    await worker.Stop();
    assert.equal(got.length, 2);
    const month = new Date().toISOString().slice(0, 7).replace('-', '_');
    assert.ok(got.every((g) => String(g['part']).replace(/^jam\./, '') === `room_summary_${month}`), `in this month's partition: ${got.map((g) => g['part']).join(',')}`);
    const plays = await r`select count(*)::int as n from jam.track_play where session_id in ${r(ids)}`;
    assert.equal(plays[0]!['n'], 4);
    const rx = await r`select sum(count)::int as n from jam.reaction_rollup where session_id in ${r(ids)}`;
    assert.equal(rx[0]!['n'], 14);
    // Redelivery is harmless.
    await new PgSummaryWriter(w).Write(first);
    const again = await r`select count(*)::int as n from jam.room_summary where session_id = ${ids[0]!}`;
    assert.equal(again[0]!['n'], 1);
    const pending = await conn.Command(['XPENDING', SUMMARY_STREAM, SUMMARY_GROUP]);
    assert.ok(Array.isArray(pending) && pending[0] === 0, 'everything acknowledged');
    const tables = await r`select count(*)::int as n from jam.room_summary`;
    assert.ok(tables[0]!['n'] >= 2, 'the table is still there');
  } finally {
    conn.Close();
    await w.end();
    await r.end();
  }
});

test('11.3 summary validation rejects anything off-shape', () => {
  const good = summary('validvalidvalidvalid01');
  assert.ok(parseSummary(JSON.stringify(good)));
  const bad: unknown[] = [
    { ...good, extra: 1 },
    { ...good, sessionId: 'short' },
    { ...good, closedAtMs: good.createdAtMs - 1 },
    { ...good, peakParticipants: -1 },
    // Over the table's CHECK (100,000): it failed in Postgres and stayed pending forever.
    { ...good, peakParticipants: MAX_PARTICIPANTS + 1 },
    { ...good, distinctParticipants: MAX_PARTICIPANTS + 1 },
    { ...good, plays: [{ videoId: 'not a video id!', atMs: 1 }] },
    { ...good, reactions: [{ minuteMs: 61000, emoji: '🔥', count: 1 }] },
    { ...good, reactions: [{ minuteMs: 60000, emoji: 'x', count: 1 }] },
    { ...good, reactions: [...good.reactions, good.reactions[0]] },
    { ...good, v: 2 },
  ];
  for (const b of bad) assert.equal(parseSummary(JSON.stringify(b)), null, JSON.stringify(b).slice(0, 80));
  assert.equal(parseSummary('{"__proto__":{}}'), null);
  assert.equal(parseSummary('not json'), null);
  assert.ok(parseSummary(JSON.stringify({ ...good, peakParticipants: MAX_PARTICIPANTS, distinctParticipants: MAX_PARTICIPANTS })), 'the CHECK bound itself is fine');
});
