/**
 * Our migration runner (11.3, ADR-0094): plain SQL files in db/migrations named NNNN_name.sql,
 * applied in order inside one transaction (a savepoint each, so a failure rolls back every
 * migration of the same run), recorded with its SHA-256 in
 * jam.schema_migrations. Runs under a Postgres advisory lock, so two deploys can't migrate at
 * once, and refuses to continue if an applied file was edited afterwards. node-pg-migrate was
 * the roadmap's choice; it failed the dependency gate on size (pg plus glob, jiti and yargs trees).
 */
import { createHash } from 'node:crypto';
import { readdirSync, readFileSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import type { Sql } from './Postgres.ts';
import { log } from '../util/log.ts';

/** The migrations shipped with this build. */
export const MIGRATIONS_DIR = join(dirname(fileURLToPath(import.meta.url)), '..', '..', 'db', 'migrations');

/** One migration file. */
export interface Migration {
  version: number;
  name: string;
  sha256: string;
  sql: string;
}

/** Reads and orders the migration files; anything not matching NNNN_name.sql is an error. */
export function loadMigrations(dir = MIGRATIONS_DIR): Migration[] {
  const out: Migration[] = [];
  for (const f of readdirSync(dir).sort()) {
    const m = /^(\d{4})_([a-z0-9_]+)\.sql$/.exec(f);
    if (!m) throw new Error(`unexpected file in migrations: ${f}`);
    const sql = readFileSync(join(dir, f), 'utf8');
    out.push({ version: Number(m[1]), name: m[2]!, sha256: createHash('sha256').update(sql).digest('hex'), sql });
  }
  out.forEach((mig, i) => {
    if (mig.version !== i + 1) throw new Error(`migrations must be numbered 0001.. without gaps (found ${mig.version} at ${i + 1})`);
  });
  return out;
}

/** Applies what is missing. Returns the versions applied now. */
export async function migrate(sql: Sql, migrations = loadMigrations()): Promise<number[]> {
  const applied: number[] = [];
  await sql.begin(async (tx) => {
    // Transaction-level advisory lock: released with the transaction, whatever happens.
    await tx`select pg_advisory_xact_lock(${7311_2026_11})`;
    await tx`create table if not exists jam.schema_migrations (
      version integer primary key, name text not null, sha256 text not null, applied_at timestamptz not null default now())`;
    const done = new Map((await tx`select version, sha256 from jam.schema_migrations`).map((r) => [Number(r['version']), String(r['sha256'])]));
    for (const m of migrations) {
      const prior = done.get(m.version);
      if (prior !== undefined) {
        if (prior !== m.sha256) throw new Error(`migration ${m.version} (${m.name}) changed after it was applied; add a new migration instead`);
        continue;
      }
      await tx.savepoint(async (sp) => {
        // Our own file from the image, never input: the one sanctioned unsafe() (see Postgres.ts).
        await sp.unsafe(m.sql);
        await sp`insert into jam.schema_migrations (version, name, sha256) values (${m.version}, ${m.name}, ${m.sha256})`;
      });
      applied.push(m.version);
      log('info', 'migrate.applied', { version: m.version, name: m.name });
    }
  });
  return applied;
}
