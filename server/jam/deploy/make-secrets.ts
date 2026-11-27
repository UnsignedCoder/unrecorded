/**
 * Creates the dev stack's secret files in deploy/secrets/ (gitignored) if they don't exist yet,
 * and the Redis TLS certificates in deploy/secrets/tls/ (make-tls.ts) if missing or expiring:
 *   node deploy/make-secrets.ts
 * 32 random bytes each, base64url. Production secrets come from the host's secret store instead
 * (JAM_OPERATIONS.md, "Production"); these files are for a laptop.
 */
import { randomBytes } from 'node:crypto';
import { existsSync, mkdirSync, writeFileSync, chmodSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { ensureDevPki } from './make-tls.ts';

const dir = join(dirname(fileURLToPath(import.meta.url)), 'secrets');
mkdirSync(dir, { recursive: true });
const names = [
  'redis_app_password', 'redis_replica_password', 'redis_sentinel_password',
  'pg_superuser_password', 'pg_migrator_password', 'pg_writer_password', 'pg_reader_password',
  'grafana_admin_password',
];
for (const n of names) {
  const f = join(dir, `${n}.txt`);
  if (existsSync(f)) continue;
  writeFileSync(f, randomBytes(32).toString('base64url'), { mode: 0o600 });
  try {
    chmodSync(f, 0o600);
  } catch {
    // Windows: NTFS ACLs of the user profile apply
  }
  console.log(`created ${n}`);
}

// Redis and Sentinel TLS (M11-26): a dev CA and certificates in secrets/tls/, renewed a week before
// they expire. The CA key is never written, so a renewal is a new CA: restart the whole stack then.
if (ensureDevPki(join(dir, 'tls'))) console.log('created the Redis TLS certificates in secrets/tls/');
