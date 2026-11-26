/**
 * `npm run test:split`: runs the FR and security suites plus the Redis-only tests against the
 * split deployment (TESTING.md). Uses JAM_TEST_REDIS if set; otherwise starts a throwaway Redis
 * container (the pinned image, loopback only, a random password) and removes it afterwards.
 */
import { spawnSync } from 'node:child_process';
import { randomBytes } from 'node:crypto';

const IMAGE = 'redis:8.10.3-alpine@sha256:7958cfbb9d152f87dadfbc89f1b0b15938f0b81ff8982feb327476f4911935c3';
const env: NodeJS.ProcessEnv = { ...process.env, JAM_TEST_TOPOLOGY: 'split' };
let container: string | null = null;

if (!env['JAM_TEST_REDIS']) {
  const password = randomBytes(18).toString('base64url');
  const port = String(16000 + Math.floor(Math.random() * 2000));
  const r = spawnSync('docker', ['run', '-d', '--rm', '-p', `127.0.0.1:${port}:6379`, IMAGE, 'redis-server', '--requirepass', password, '--save', '', '--appendonly', 'no'], { encoding: 'utf8' });
  if (r.status !== 0) {
    console.error(`could not start the test Redis (is Docker running?): ${r.stderr}`);
    process.exit(2);
  }
  container = r.stdout.trim();
  env['JAM_TEST_REDIS'] = `127.0.0.1:${port}`;
  env['JAM_TEST_REDIS_PASSWORD'] = password;
}

const files = ['test/fr/*.test.ts', 'test/security.test.ts', 'test/phase11-single.test.ts', 'test/split/*.test.ts'];
const t = spawnSync(process.execPath, ['--test', '--test-concurrency=1', ...files], { env, stdio: 'inherit' });
if (container) spawnSync('docker', ['rm', '-f', container], { stdio: 'ignore' });
process.exit(t.status ?? 1);
