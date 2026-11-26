/**
 * Generates protocol/jam/generated/jam-types.ts from the JSON Schemas in protocol/jam/schemas.
 *
 * Our own ~200-line generator instead of a codegen package (ADR-0065): the schemas use a small,
 * closed keyword subset, and a generator that understands only that subset fails loudly on
 * anything else, which is what keeps the TypeScript, the server's validator and valijson on the
 * C++ side reading the same contract.
 *
 * Usage: node protocol/jam/tools/gen-types.ts          (write the file)
 *        node protocol/jam/tools/gen-types.ts --check  (exit 1 if the file is out of date)
 */
import { readFileSync, writeFileSync, existsSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';

type Json = null | boolean | number | string | Json[] | { [k: string]: Json };
type SchemaObj = { [k: string]: Json };

/** Schema files, in output order, and how their definition names become TypeScript names. */
const FILES: ReadonlyArray<{ file: string; naming: 'as-is' | 'event' | 'command' }> = [
  { file: 'common.schema.json', naming: 'as-is' },
  { file: 'envelope.schema.json', naming: 'as-is' },
  { file: 'events.schema.json', naming: 'event' },
  { file: 'commands.schema.json', naming: 'command' },
  { file: 'rest.schema.json', naming: 'as-is' },
];

/** The keyword subset. Anything else is an error, here and in the server's validator. */
const KEYWORDS = new Set([
  '$schema', '$id', '$ref', 'title', 'description', 'definitions', 'type', 'properties', 'required',
  'additionalProperties', 'items', 'minItems', 'maxItems', 'enum', 'const', 'minLength', 'maxLength',
  'pattern', 'minimum', 'maximum', 'oneOf',
]);

/** A lower-case snake_case definition key is a message type; PascalCase keys are helpers. */
function isMessageKey(key: string): boolean {
  return /^[a-z][a-z_]*$/.test(key);
}

function pascal(snake: string): string {
  return snake.split('_').map((p) => p.charAt(0).toUpperCase() + p.slice(1)).join('');
}

/** TypeScript name of a definition in a file. */
function tsName(naming: string, key: string): string {
  if (!isMessageKey(key)) return key;
  if (naming === 'event') return `${pascal(key)}Event`;
  if (naming === 'command') return `${pascal(key)}Command`;
  return pascal(key);
}

function isObj(v: Json | undefined): v is SchemaObj {
  return typeof v === 'object' && v !== null && !Array.isArray(v);
}

function main(): void {
  const here = dirname(fileURLToPath(import.meta.url));
  const schemaDir = join(here, '..', 'schemas');
  const outPath = join(here, '..', 'generated', 'jam-types.ts');

  const docs = new Map<string, SchemaObj>();
  for (const { file } of FILES) {
    const parsed = JSON.parse(readFileSync(join(schemaDir, file), 'utf8')) as Json;
    if (!isObj(parsed)) throw new Error(`${file}: not an object`);
    docs.set(file, parsed);
  }

  const names = new Map<string, string>(); // "file#key" -> ts name
  const used = new Set<string>();
  for (const { file, naming } of FILES) {
    const defs = docs.get(file)!['definitions'];
    if (!isObj(defs)) throw new Error(`${file}: no definitions`);
    for (const key of Object.keys(defs)) {
      const name = tsName(naming, key);
      if (used.has(name)) throw new Error(`duplicate TypeScript name ${name}`);
      used.add(name);
      names.set(`${file}#${key}`, name);
    }
  }

  function refName(ref: string, currentFile: string): string {
    const m = /^([a-z]+\.schema\.json)?#\/definitions\/([A-Za-z0-9_]+)$/.exec(ref);
    if (!m) throw new Error(`unsupported $ref ${ref}`);
    const file = m[1] ?? currentFile;
    const name = names.get(`${file}#${m[2]}`);
    if (!name) throw new Error(`unresolved $ref ${ref} in ${currentFile}`);
    return name;
  }

  function checkKeywords(s: SchemaObj, where: string): void {
    for (const k of Object.keys(s)) {
      if (!KEYWORDS.has(k)) throw new Error(`${where}: unsupported keyword ${k}`);
    }
  }

  function literal(v: Json): string {
    if (typeof v === 'string' || typeof v === 'number' || typeof v === 'boolean' || v === null) return JSON.stringify(v);
    throw new Error('enum/const must be primitive');
  }

  function typeOf(s: Json, file: string, where: string, indent: string): string {
    if (!isObj(s)) throw new Error(`${where}: schema must be an object`);
    checkKeywords(s, where);
    if (typeof s['$ref'] === 'string') return refName(s['$ref'], file);
    if (Array.isArray(s['oneOf'])) {
      return s['oneOf'].map((sub, i) => typeOf(sub, file, `${where}/oneOf/${i}`, indent)).join(' | ');
    }
    if (s['const'] !== undefined) return literal(s['const']);
    if (Array.isArray(s['enum'])) return s['enum'].map(literal).join(' | ');
    const t = s['type'];
    const types = Array.isArray(t) ? t : [t];
    return types.map((one) => {
      switch (one) {
        case 'string': return 'string';
        case 'integer':
        case 'number': return 'number';
        case 'boolean': return 'boolean';
        case 'null': return 'null';
        case 'array': return `Array<${typeOf(s['items'] ?? {}, file, `${where}/items`, indent)}>`;
        case 'object': return objectBody(s, file, where, indent);
        default: throw new Error(`${where}: unsupported type ${String(one)}`);
      }
    }).join(' | ');
  }

  function doc(s: SchemaObj, indent: string): string {
    const d = s['description'];
    if (typeof d !== 'string') return '';
    return `${indent}/** ${d.replace(/\*\//g, '* /')} */\n`;
  }

  function objectBody(s: SchemaObj, file: string, where: string, indent: string): string {
    const props = s['properties'];
    const required = new Set(Array.isArray(s['required']) ? s['required'].map(String) : []);
    if (!isObj(props) || Object.keys(props).length === 0) {
      return s['additionalProperties'] === false ? 'Record<string, never>' : 'Record<string, unknown>';
    }
    const inner = `${indent}  `;
    let out = '{\n';
    for (const [key, sub] of Object.entries(props)) {
      if (!isObj(sub)) throw new Error(`${where}/${key}: schema must be an object`);
      out += doc(sub, inner);
      out += `${inner}${key}${required.has(key) ? '' : '?'}: ${typeOf(sub, file, `${where}/${key}`, inner)};\n`;
    }
    for (const r of required) {
      if (!(r in props)) throw new Error(`${where}: required ${r} has no property`);
    }
    return `${out}${indent}}`;
  }

  let out = '// GENERATED by protocol/jam/tools/gen-types.ts from protocol/jam/schemas. Do not edit.\n';
  out += '// Regenerate: npm run gen (in server/jam). The --check mode runs in the server tests.\n\n';
  const serverTypes: Array<[string, string]> = [];
  const clientTypes: Array<[string, string]> = [];

  for (const { file, naming } of FILES) {
    const root = docs.get(file)!;
    checkKeywords(root, file);
    out += `// ---- ${file} ----\n\n`;
    const defs = root['definitions'] as SchemaObj;
    for (const [key, sub] of Object.entries(defs)) {
      if (!isObj(sub)) throw new Error(`${file}#${key}: schema must be an object`);
      const name = names.get(`${file}#${key}`)!;
      const where = `${file}#/definitions/${key}`;
      out += doc(sub, '');
      const body = typeOf(sub, file, where, '');
      out += body.startsWith('{\n') ? `export interface ${name} ${body}\n\n` : `export type ${name} = ${body};\n\n`;
      if (naming === 'event' && isMessageKey(key)) serverTypes.push([key, name]);
      if (naming === 'command' && isMessageKey(key)) clientTypes.push([key, name]);
    }
  }

  const map = (iface: string, list: Array<[string, string]>): string =>
    `export interface ${iface} {\n${list.map(([k, n]) => `  ${k}: ${n};\n`).join('')}}\n\n`;
  out += '// ---- message maps ----\n\n';
  out += map('ServerEventMap', serverTypes);
  out += map('ClientCommandMap', clientTypes);
  out += 'export type ServerEventType = keyof ServerEventMap;\n';
  out += 'export type ClientCommandType = keyof ClientCommandMap;\n\n';
  out += '/** A server to client frame, discriminated by type. */\n';
  out += 'export type ServerMessage = { [K in ServerEventType]: { type: K; seq: number; ts: number; payload: ServerEventMap[K] } }[ServerEventType];\n\n';
  out += '/** A client to server frame, discriminated by type. */\n';
  out += 'export type ClientMessage = { [K in ClientCommandType]: { type: K; seq: number; ts: number; payload: ClientCommandMap[K] } }[ClientCommandType];\n\n';
  out += `export const SERVER_EVENT_TYPES = ${JSON.stringify(serverTypes.map(([k]) => k))} as const;\n`;
  out += `export const CLIENT_COMMAND_TYPES = ${JSON.stringify(clientTypes.map(([k]) => k))} as const;\n`;

  if (process.argv.includes('--check')) {
    // Line endings follow the checkout (.gitattributes text=auto), so compare them normalised.
    const current = existsSync(outPath) ? readFileSync(outPath, 'utf8').replace(/\r\n/g, '\n') : '';
    if (current !== out) {
      process.stderr.write('protocol/jam/generated/jam-types.ts is out of date: run npm run gen in server/jam\n');
      process.exit(1);
    }
    process.stdout.write('jam-types.ts is up to date\n');
    return;
  }
  writeFileSync(outPath, out);
  process.stdout.write(`wrote ${outPath}\n`);
}

main();
