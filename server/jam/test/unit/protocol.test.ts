/**
 * 10.1: the schemas load under our keyword subset, the examples the C++ side will reuse pass or
 * fail as labelled, the validator's safety rules hold, and the generated types are current.
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { spawnSync } from 'node:child_process';
import { Protocol } from '../../src/protocol/Protocol.ts';
import { SchemaSet } from '../../src/protocol/validator.ts';

const here = dirname(fileURLToPath(import.meta.url));
const protocolDir = join(here, '..', '..', '..', '..', 'protocol', 'jam');
const examples = (name: string): unknown => JSON.parse(readFileSync(join(protocolDir, 'examples', name), 'utf8'));
const proto = new Protocol();

test('every valid client example parses', () => {
  for (const frame of examples('client-valid.json') as unknown[]) {
    const r = proto.ParseClientFrame(JSON.stringify(frame));
    assert.ok(r.ok, `${JSON.stringify(frame).slice(0, 80)}: ${r.ok ? '' : r.error}`);
  }
});

test('every invalid client example is rejected', () => {
  for (const { why, frame } of examples('client-invalid.json') as Array<{ why: string; frame: unknown }>) {
    // Build the text by hand for the __proto__ case: JSON.stringify would drop a real prototype.
    const text = why.startsWith('__proto__') ? '{"type":"resync","seq":1,"ts":0,"payload":{"__proto__":{"polluted":true}}}' : JSON.stringify(frame);
    const r = proto.ParseClientFrame(text);
    assert.equal(r.ok, false, why);
  }
  assert.equal(({} as Record<string, unknown>)['polluted'], undefined, 'Object.prototype untouched');
});

test('every valid server example validates', () => {
  for (const frame of examples('server-valid.json') as unknown[]) {
    const r = proto.ValidateServerMessage(frame);
    assert.ok(r.ok, `${JSON.stringify(frame).slice(0, 80)}: ${r.ok ? '' : r.error}`);
  }
});

test('state_delta needs exactly one matching alternative', () => {
  const bad = { type: 'state_delta', seq: 1, ts: 1, payload: { op: 'queue_remove', item_id: 'q1', playback: {} } };
  assert.equal(proto.ValidateServerMessage(bad).ok, false);
});

test('non-JSON and oversized structures fail cleanly', () => {
  assert.equal(proto.ParseClientFrame('{').ok, false);
  assert.equal(proto.ParseClientFrame('[]').ok, false);
  const deep = '['.repeat(5000) + ']'.repeat(5000);
  assert.equal(proto.ParseClientFrame(deep).ok, false);
});

test('error messages never echo the offending value', () => {
  const r = proto.ParseClientFrame(JSON.stringify({ type: 'chat', seq: 1, ts: 0, payload: { text: 'x'.repeat(600) + 'SECRET' } }));
  assert.equal(r.ok, false);
  assert.ok(!r.ok && !r.error.includes('SECRET'));
});

test('the validator refuses keywords outside the subset', () => {
  const s = new SchemaSet();
  s.Add('a.schema.json', { definitions: { X: { type: 'string', format: 'email' } } });
  assert.throws(() => s.Seal(), /unsupported keyword format/);
});

test('the validator refuses ReDoS-shaped and unanchored patterns', () => {
  for (const pattern of ['^(a+)+$', '^(ab)*$', 'abc', '^(a)\\1$']) {
    const s = new SchemaSet();
    s.Add('a.schema.json', { definitions: { X: { type: 'string', pattern } } });
    assert.throws(() => s.Seal(), /pattern/, pattern);
  }
});

test('the validator refuses unresolved references', () => {
  const s = new SchemaSet();
  s.Add('a.schema.json', { definitions: { X: { $ref: 'b.schema.json#/definitions/Y' } } });
  assert.throws(() => s.Seal(), /unresolved/);
});

test('string lengths count code points, as JSON Schema does', () => {
  const s = new SchemaSet();
  s.Add('a.schema.json', { definitions: { X: { type: 'string', maxLength: 2 } } });
  s.Seal();
  const twoEmoji = String.fromCodePoint(0x1f525, 0x1f3b6); // 4 UTF-16 units, 2 code points
  assert.ok(s.Validate('a.schema.json', 'X', twoEmoji).ok);
  assert.equal(s.Validate('a.schema.json', 'X', twoEmoji + 'a').ok, false);
});

test('integers must be safe integers', () => {
  const r = proto.ParseClientFrame('{"type":"resync","seq":9007199254740993,"ts":0,"payload":{}}');
  assert.equal(r.ok, false);
});

test('generated TypeScript types are up to date with the schemas', () => {
  const r = spawnSync(process.execPath, [join(protocolDir, 'tools', 'gen-types.ts'), '--check'], { encoding: 'utf8' });
  assert.equal(r.status, 0, r.stderr);
});
