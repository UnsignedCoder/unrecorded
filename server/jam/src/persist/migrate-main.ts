/**
 * `npm run migrate` / `node src/persist/migrate-main.ts`: applies db/migrations as jam_migrator.
 * Run once per deploy before the new persistence worker starts (JAM_OPERATIONS.md).
 */
import { connectPg, pgOptionsFromEnv } from './Postgres.ts';
import { migrate } from './migrate.ts';
import { log } from '../util/log.ts';

const sql = connectPg(await pgOptionsFromEnv('migrator'));
try {
  const applied = await migrate(sql);
  log('info', 'migrate.done', { applied: applied.length });
} finally {
  await sql.end({ timeout: 5 });
}
