/**
 * `npm run test:split`: runs the FR and security suites plus the Redis/Postgres tests against the
 * split deployment (TESTING.md). Uses JAM_TEST_REDIS / JAM_TEST_PG if set; otherwise starts
 * throwaway containers (the pinned images, loopback only, random passwords, the repository's
 * db/init script) and removes them afterwards. A second Redis speaks TLS only and demands client
 * certificates from a fresh dev PKI (JAM_TEST_REDIS_TLS, M11-26).
 */
import { spawnSync } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { makeDevPki, writeDevPki } from '../../deploy/make-tls.ts';

const REDIS_IMAGE = 'redis:8.10.3-alpine@sha256:7958cfbb9d152f87dadfbc89f1b0b15938f0b81ff8982feb327476f4911935c3';
const PG_IMAGE = 'postgres:18.7-alpine@sha256:0115267ab5a509022df9319c77be365cef335adb71556c75f60f5360ee247e71';
const here = dirname(fileURLToPath(import.meta.url));
const env: NodeJS.ProcessEnv = { ...process.env, JAM_TEST_TOPOLOGY: 'split' };
const containers: string[] = [];
const tempDirs: string[] = [];
const secret = (): string => randomBytes(18).toString('base64url');
const port = (): string => String(16000 + Math.floor(Math.random() * 4000));

function docker(args: string[]): string {
  const r = spawnSync('docker', args, { encoding: 'utf8' });
  if (r.status !== 0) throw new Error(`docker ${args[0]} failed (is Docker running?): ${r.stderr.slice(0, 300)}`);
  return r.stdout.trim();
}

function cleanup(): void {
  for (const c of containers) spawnSync('docker', ['rm', '-f', c], { stdio: 'ignore' });
  for (const d of tempDirs) rmSync(d, { recursive: true, force: true });
}

try {
  if (!env['JAM_TEST_REDIS']) {
    const password = secret();
    const p = port();
    containers.push(docker(['run', '-d', '--rm', '-p', `127.0.0.1:${p}:6379`, REDIS_IMAGE, 'redis-server', '--requirepass', password, '--save', '', '--appendonly', 'no']));
    env['JAM_TEST_REDIS'] = `127.0.0.1:${p}`;
    env['JAM_TEST_REDIS_PASSWORD'] = password;
  }
  if (!env['JAM_TEST_REDIS_TLS']) {
    // M11-26: a second Redis that speaks only TLS and demands a client certificate, with a fresh
    // dev PKI in a throwaway directory (test/split/redis-tls.test.ts).
    const dir = mkdtempSync(join(tmpdir(), 'jam-redis-tls-'));
    tempDirs.push(dir);
    writeDevPki(dir, makeDevPki(['localhost', '127.0.0.1']));
    const password = secret();
    const p = port();
    // On Linux the bind mount keeps host modes (0700 dir, 0600 files): run as the owner.
    const user = typeof process.getuid === 'function' ? ['--user', `${process.getuid()}:${process.getgid?.() ?? 0}`] : [];
    containers.push(docker([
      'run', '-d', '--rm', ...user, '-p', `127.0.0.1:${p}:6379`, '-v', `${dir}:/tls:ro`, REDIS_IMAGE, 'redis-server',
      '--port', '0', '--tls-port', '6379', '--tls-cert-file', '/tls/redis-server.crt', '--tls-key-file', '/tls/redis-server.key',
      '--tls-ca-cert-file', '/tls/ca.crt', '--tls-auth-clients', 'yes', '--tls-protocols', 'TLSv1.2 TLSv1.3',
      '--requirepass', password, '--save', '', '--appendonly', 'no',
    ]));
    env['JAM_TEST_REDIS_TLS'] = `127.0.0.1:${p}`;
    env['JAM_TEST_REDIS_TLS_DIR'] = dir;
    env['JAM_TEST_REDIS_TLS_PASSWORD'] = password;
  }
  if (!env['JAM_TEST_PG']) {
    const p = port();
    const su = secret();
    for (const role of ['MIGRATOR', 'WRITER', 'READER']) env[`JAM_TEST_PG_${role}_PASSWORD`] = secret();
    const id = docker([
      'run', '-d', '--rm', '-p', `127.0.0.1:${p}:5432`,
      '-e', `POSTGRES_PASSWORD=${su}`, '-e', 'POSTGRES_DB=jam',
      '-e', `JAM_PG_MIGRATOR_PASSWORD=${env['JAM_TEST_PG_MIGRATOR_PASSWORD']}`,
      '-e', `JAM_PG_WRITER_PASSWORD=${env['JAM_TEST_PG_WRITER_PASSWORD']}`,
      '-e', `JAM_PG_READER_PASSWORD=${env['JAM_TEST_PG_READER_PASSWORD']}`,
      '-v', `${join(here, '..', '..', 'db', 'init')}:/docker-entrypoint-initdb.d:ro`,
      PG_IMAGE,
    ]);
    containers.push(id);
    // Ready = the init script ran and the server restarted for real (not the init-time server).
    const deadline = Date.now() + 60000;
    for (;;) {
      const r = spawnSync('docker', ['exec', '-e', `PGPASSWORD=${su}`, id, 'psql', '-U', 'postgres', '-d', 'jam', '-h', '127.0.0.1', '-tAc', "select count(*) from pg_roles where rolname like 'jam_%'"], { encoding: 'utf8' });
      if (r.status === 0 && r.stdout.trim() === '3') break;
      if (Date.now() > deadline) throw new Error('test Postgres did not come up');
      spawnSync(process.execPath, ['-e', 'setTimeout(() => {}, 500)']);
    }
    env['JAM_TEST_PG'] = `127.0.0.1:${p}`;
  }
  const files = ['test/fr/*.test.ts', 'test/security.test.ts', 'test/phase11-single.test.ts', 'test/split/*.test.ts'];
  const t = spawnSync(process.execPath, ['--test', '--test-concurrency=1', ...files], { env, stdio: 'inherit' });
  cleanup();
  process.exit(t.status ?? 1);
} catch (e) {
  console.error(String(e));
  cleanup();
  process.exit(2);
}
