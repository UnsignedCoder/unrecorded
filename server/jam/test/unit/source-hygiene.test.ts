/**
 * Static checks over our own server and protocol sources (M10-20, M10-24):
 * - no eval, new Function, string timers, computed require or dynamic import;
 * - no invisible or bidi-control characters (Trojan Source, CVE-2021-42574): text cleaning must
 *   spell such characters as escapes, never as raw characters a reviewer can't see.
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readdirSync, readFileSync } from 'node:fs';
import { join, dirname, relative } from 'node:path';
import { fileURLToPath } from 'node:url';

const here = dirname(fileURLToPath(import.meta.url));
const serverRoot = join(here, '..', '..');
const protocolRoot = join(serverRoot, '..', '..', 'protocol', 'jam');

function walk(dir: string): string[] {
  return readdirSync(dir, { withFileTypes: true }).flatMap((e) => {
    if (e.name === 'node_modules') return [];
    const p = join(dir, e.name);
    return e.isDirectory() ? walk(p) : /\.(ts|json)$/.test(e.name) ? [p] : [];
  });
}

const files = [...walk(join(serverRoot, 'src')), ...walk(join(serverRoot, 'test')), ...walk(protocolRoot)];

// Built from code points so this file itself stays free of them.
const ranges: Array<[number, number]> = [[0x200b, 0x200c], [0x200e, 0x200f], [0x2028, 0x202e], [0x2060, 0x2064], [0x2066, 0x2069], [0xfeff, 0xfeff], [0xfff9, 0xfffb]];
const INVISIBLE = new RegExp(`[${ranges.map(([a, b]) => `${String.fromCharCode(a)}-${String.fromCharCode(b)}`).join('')}]`, 'u');

test('no invisible or bidi-control characters in our sources', () => {
  assert.ok(files.length > 20);
  for (const f of files) {
    const text = readFileSync(f, 'utf8');
    assert.ok(!INVISIBLE.test(text), `${relative(serverRoot, f)} contains an invisible or bidi character`);
  }
});

test('SQL only through tagged templates: unsafe() appears only in the migration runner (M11)', () => {
  for (const f of walk(join(serverRoot, 'src')).filter((p) => p.endsWith('.ts'))) {
    const code = readFileSync(f, 'utf8').replace(/\/\*[\s\S]*?\*\//g, '').replace(/\/\/.*$/gm, '');
    const rel = relative(serverRoot, f).replace(/\\/g, '/');
    if (rel === 'src/persist/migrate.ts') continue;
    assert.ok(!/\.unsafe\s*\(/.test(code), `${rel} calls unsafe()`);
    // A query built with + or a non-tagged template call (sql(`...${x}`)) would bypass binding.
    assert.ok(!/\b(sql|tx|sp)\s*\(\s*`/.test(code), `${rel} passes a template string to sql() instead of tagging it`);
  }
});

test('TLS verification is never switched off in code: one rejectUnauthorized, tied to the dev flag (M11-26)', () => {
  const uses: string[] = [];
  for (const f of walk(join(serverRoot, 'src')).filter((p) => p.endsWith('.ts'))) {
    const code = readFileSync(f, 'utf8').replace(/\/\*[\s\S]*?\*\//g, '').replace(/\/\/.*$/gm, '');
    const rel = relative(serverRoot, f).replace(/\\/g, '/');
    assert.ok(!/rejectUnauthorized\s*:\s*(false|0)\b/.test(code), `${rel} disables certificate checks`);
    assert.ok(!/NODE_TLS_REJECT_UNAUTHORIZED|checkServerIdentity/.test(code), `${rel} weakens certificate checks`);
    for (const m of code.matchAll(/rejectUnauthorized\s*:[^,}]*/g)) uses.push(`${rel}: ${m[0].trim()}`);
  }
  assert.deepEqual(uses, ['src/redis/RedisClient.ts: rejectUnauthorized: t.bInsecureSkipVerify !== true']);
});

test('no eval, new Function, string timers, computed require or dynamic import in src', () => {
  const banned: Array<[RegExp, string]> = [
    [/\beval\s*\(/, 'eval('],
    [/\bnew\s+Function\s*\(/, 'new Function('],
    [/\bFunction\s*\(\s*['"`]/, 'Function("...")'],
    [/\bset(Timeout|Interval)\s*\(\s*['"`]/, 'string timer'],
    [/\brequire\s*\(/, 'require('],
    [/\bimport\s*\(/, 'dynamic import('],
    [/\bvm\.(run|compile)/, 'node:vm'],
  ];
  for (const f of walk(join(serverRoot, 'src')).filter((p) => p.endsWith('.ts'))) {
    const code = readFileSync(f, 'utf8').replace(/\/\*[\s\S]*?\*\//g, '').replace(/\/\/.*$/gm, '');
    for (const [re, what] of banned) assert.ok(!re.test(code), `${relative(serverRoot, f)} uses ${what}`);
  }
});
