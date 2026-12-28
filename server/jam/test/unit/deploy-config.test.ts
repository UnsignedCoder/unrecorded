/**
 * Deployment files that must agree with each other and with the code (code review batch 4):
 * every gateway's stop grace outlasts its drain window, and the image version is package.json's
 * everywhere it is written down. Plain text checks: no YAML parser among our dependencies.
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { defaultConfig } from '../../src/config.ts';

const root = join(dirname(fileURLToPath(import.meta.url)), '..', '..');
const read = (p: string): string => readFileSync(join(root, p), 'utf8').replace(/\r\n/g, '\n');

/** The indented block of one top-level service (or anchor) in a compose file. */
function block(yaml: string, header: RegExp): string {
  const lines = yaml.split('\n');
  const start = lines.findIndex((l) => header.test(l));
  assert.ok(start >= 0, `no ${header}`);
  const indent = /^ */.exec(lines[start]!)![0].length;
  const end = lines.findIndex((l, i) => i > start && l.trim() !== '' && /^ */.exec(l)![0].length <= indent);
  return lines.slice(start, end < 0 ? undefined : end).join('\n');
}

const seconds = (b: string): number | null => {
  const m = /stop_grace_period:\s*(\d+)s\b/.exec(b);
  return m ? Number(m[1]) : null;
};
const drainMs = (b: string): number | null => {
  const m = /JAM_DRAIN_WINDOW_MS:\s*"?(\d+)"?/.exec(b);
  return m ? Number(m[1]) : null;
};

test('compose: every gateway, the canary included, gets more stop grace than its drain window', () => {
  const dev = read('deploy/compose.yaml');
  const prod = read('deploy/prod/compose.prod.yaml');
  const node = block(dev, /^x-node: &node/);
  const nodeGrace = seconds(node);
  assert.ok(nodeGrace !== null, 'x-node sets stop_grace_period');
  assert.ok(nodeGrace * 1000 > drainMs(node)!, 'dev gateways');
  for (const name of ['gateway-1', 'gateway-2']) {
    const b = block(prod, new RegExp(`^  ${name}:`));
    const drain = drainMs(b) ?? drainMs(node) ?? defaultConfig().drainWindowMs;
    assert.ok((seconds(b) ?? nodeGrace) * 1000 > drain, `${name}: grace over drain`);
  }
  // The canary is defined in prod only and doesn't inherit x-node: it must say both itself.
  const canary = block(prod, /^  gateway-canary:/);
  const grace = seconds(canary);
  const drain = drainMs(canary);
  assert.ok(grace !== null, 'gateway-canary sets stop_grace_period (Docker\'s default is 10 s)');
  assert.ok(drain !== null, 'gateway-canary sets JAM_DRAIN_WINDOW_MS');
  assert.ok(grace * 1000 > drain, `gateway-canary: ${grace} s grace over ${drain} ms drain`);
  assert.equal(drain, drainMs(block(prod, /^  gateway-1:/)), 'the canary drains like the gateways it stands beside');
});

test('the image version is package.json\'s in the Dockerfile, compose, user data and /meta', () => {
  const version = (JSON.parse(read('package.json')) as { version: string }).version;
  const dockerfile = read('Dockerfile');
  assert.equal(/^ARG JAM_VERSION=(\S+)$/m.exec(dockerfile)?.[1], version, 'Dockerfile ARG JAM_VERSION');
  assert.match(dockerfile, /LABEL [^\n]*org\.opencontainers\.image\.version="\$\{JAM_VERSION\}"/);
  for (const m of dockerfile.matchAll(/unrecorded-jam:(\d+\.\d+\.\d+)/g)) assert.equal(m[1], version, 'Dockerfile build example');
  assert.equal(/image: unrecorded-jam:(\S+)/.exec(read('deploy/compose.yaml'))?.[1], version, 'deploy/compose.yaml');
  assert.equal(/IMAGE_TAG="unrecorded-jam:([^"]+)"/.exec(read('deploy/aws/user-data.sh'))?.[1], version, 'deploy/aws/user-data.sh');
  assert.equal(defaultConfig().serverVersion, version, 'config.ts serverVersion (GET /meta)');
});
