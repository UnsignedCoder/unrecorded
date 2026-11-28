/**
 * A minimal JSON Schema (draft-07 subset) validator for our own protocol schemas.
 *
 * Why not ajv (ADR-0065): ajv compiles schemas to JavaScript with `new Function`, which our
 * "no eval" rule forbids, and pulls four packages for features we don't use. Our schemas use a
 * closed keyword subset; this validator rejects any other keyword when the schemas load, so a
 * schema can't silently rely on something only valijson (C++) understands.
 *
 * Safety properties:
 * - Recursion follows the schema, never the data: every object is closed and no schema is
 *   recursive, so a deeply nested payload can't drive deep recursion.
 * - Own properties only (Object.keys / Object.hasOwn); a `__proto__` key in parsed JSON is just
 *   an unknown property and fails additionalProperties.
 * - Patterns are authored by us, compiled once with the `u` flag, and must pass a
 *   no-nested-quantifier check at load (ReDoS guard).
 * - Error messages carry paths and keywords, never data values.
 */

type Json = null | boolean | number | string | Json[] | { [k: string]: Json };
type SchemaObj = { [k: string]: Json };

/** The supported keywords. Annotations are accepted and ignored. */
const KEYWORDS = new Set([
  '$schema', '$id', '$ref', 'title', 'description', 'definitions', 'type', 'properties', 'required',
  'additionalProperties', 'items', 'minItems', 'maxItems', 'enum', 'const', 'minLength', 'maxLength',
  'pattern', 'minimum', 'maximum', 'oneOf',
]);

/** Result of a validation. */
export type ValidationResult = { ok: true } | { ok: false; error: string };

const OK: ValidationResult = { ok: true };

function isObj(v: unknown): v is SchemaObj {
  return typeof v === 'object' && v !== null && !Array.isArray(v);
}

/** Length in Unicode code points, as JSON Schema counts it. */
function codePointLength(s: string): number {
  let n = 0;
  for (let i = 0; i < s.length; i++) {
    const c = s.charCodeAt(i);
    if (c >= 0xd800 && c <= 0xdbff && i + 1 < s.length) {
      const d = s.charCodeAt(i + 1);
      if (d >= 0xdc00 && d <= 0xdfff) i++;
    }
    n++;
  }
  return n;
}

/** Rejects patterns with a quantified group or back-reference (the shapes behind ReDoS). */
function assertSafePattern(p: string, where: string): void {
  if (/\)[*+?{]/.test(p) || /\\[1-9]/.test(p) || !p.startsWith('^') || !p.endsWith('$')) {
    throw new Error(`${where}: pattern must be anchored and free of quantified groups`);
  }
}

/** A set of schema documents with cross-file $ref resolution. */
export class SchemaSet {
  /** Loaded documents by file name ($id). */
  private readonly Docs = new Map<string, SchemaObj>();
  /** Compiled patterns, keyed by the schema object that holds them. */
  private readonly Patterns = new WeakMap<SchemaObj, RegExp>();
  /** Which document each schema object belongs to, for relative $ref. */
  private readonly Owner = new WeakMap<SchemaObj, string>();

  /** Adds a document; call Seal() once all are added. */
  Add(file: string, doc: unknown): void {
    if (!isObj(doc)) throw new Error(`${file}: schema document must be an object`);
    this.Docs.set(file, doc);
  }

  /** Checks keywords, compiles patterns and resolves every $ref once. Throws on any problem. */
  Seal(): void {
    for (const [file, doc] of this.Docs) this.Walk(doc, file, file);
  }

  /** True if the document has a definition with this key. */
  Has(file: string, key: string): boolean {
    const defs = this.Docs.get(file)?.['definitions'];
    return isObj(defs) && Object.hasOwn(defs, key);
  }

  /** Validates value against `file#/definitions/key`. */
  Validate(file: string, key: string, value: unknown): ValidationResult {
    const schema = this.Resolve(`${file}#/definitions/${key}`, file);
    return this.Check(schema, value, '');
  }

  private Walk(s: Json, file: string, where: string): void {
    if (!isObj(s)) throw new Error(`${where}: schema must be an object`);
    this.Owner.set(s, file);
    for (const k of Object.keys(s)) {
      if (!KEYWORDS.has(k)) throw new Error(`${where}: unsupported keyword ${k}`);
    }
    if (typeof s['pattern'] === 'string') {
      assertSafePattern(s['pattern'], where);
      this.Patterns.set(s, new RegExp(s['pattern'], 'u'));
    }
    for (const k of ['enum', 'const'] as const) {
      const v = s[k];
      const list = k === 'enum' ? (Array.isArray(v) ? v : []) : v === undefined ? [] : [v];
      for (const item of list) {
        if (typeof item === 'object' && item !== null) throw new Error(`${where}: ${k} must be primitive`);
      }
    }
    if (typeof s['$ref'] === 'string') this.Resolve(s['$ref'], file);
    for (const k of ['definitions', 'properties'] as const) {
      const m = s[k];
      if (isObj(m)) for (const [name, sub] of Object.entries(m)) this.Walk(sub, file, `${where}/${k}/${name}`);
    }
    if (isObj(s['additionalProperties'])) this.Walk(s['additionalProperties'], file, `${where}/additionalProperties`);
    if (s['items'] !== undefined) this.Walk(s['items'], file, `${where}/items`);
    if (Array.isArray(s['oneOf'])) s['oneOf'].forEach((sub, i) => this.Walk(sub, file, `${where}/oneOf/${i}`));
  }

  private Resolve(ref: string, currentFile: string): SchemaObj {
    const m = /^([a-z][a-z_]*\.schema\.json)?#\/definitions\/([A-Za-z0-9_]+)$/.exec(ref);
    if (!m) throw new Error(`unsupported $ref ${ref}`);
    const file = m[1] ?? currentFile;
    const defs = this.Docs.get(file)?.['definitions'];
    const key = m[2]!;
    const target = isObj(defs) && Object.hasOwn(defs, key) ? defs[key] : undefined;
    if (!isObj(target)) throw new Error(`unresolved $ref ${ref}`);
    return target;
  }

  private Check(s: SchemaObj, v: unknown, path: string): ValidationResult {
    const at = path === '' ? '/' : path;
    const ref = s['$ref'];
    if (typeof ref === 'string') {
      return this.Check(this.Resolve(ref, this.Owner.get(s) ?? ''), v, path);
    }

    const one = s['oneOf'];
    if (Array.isArray(one)) {
      let matches = 0;
      for (const sub of one) if (isObj(sub) && this.Check(sub, v, path).ok) matches++;
      if (matches !== 1) return { ok: false, error: `${at}: must match exactly one alternative` };
    }

    const t = s['type'];
    if (t !== undefined) {
      const types = Array.isArray(t) ? t : [t];
      if (!types.some((one) => typeMatches(String(one), v))) return { ok: false, error: `${at}: wrong type` };
    }

    if (s['const'] !== undefined && v !== s['const']) return { ok: false, error: `${at}: must be the constant` };
    const en = s['enum'];
    if (Array.isArray(en) && !en.some((e) => e === v)) return { ok: false, error: `${at}: not an allowed value` };

    if (typeof v === 'string') {
      const max = s['maxLength'];
      const min = s['minLength'];
      if (typeof max === 'number' && v.length > max && codePointLength(v) > max) return { ok: false, error: `${at}: too long` };
      if (typeof min === 'number' && codePointLength(v) < min) return { ok: false, error: `${at}: too short` };
      const re = this.Patterns.get(s);
      if (re && !re.test(v)) return { ok: false, error: `${at}: bad format` };
    }

    if (typeof v === 'number') {
      const min = s['minimum'];
      const max = s['maximum'];
      if (typeof min === 'number' && v < min) return { ok: false, error: `${at}: below minimum` };
      if (typeof max === 'number' && v > max) return { ok: false, error: `${at}: above maximum` };
    }

    if (Array.isArray(v)) {
      const min = s['minItems'];
      const max = s['maxItems'];
      if (typeof max === 'number' && v.length > max) return { ok: false, error: `${at}: too many items` };
      if (typeof min === 'number' && v.length < min) return { ok: false, error: `${at}: too few items` };
      const items = s['items'];
      if (isObj(items)) {
        for (let i = 0; i < v.length; i++) {
          const r = this.Check(items, v[i], `${path}/${i}`);
          if (!r.ok) return r;
        }
      }
    }

    if (isObj(v)) {
      const props = isObj(s['properties']) ? s['properties'] : {};
      const req = s['required'];
      if (Array.isArray(req)) {
        for (const r of req) {
          if (typeof r === 'string' && !Object.hasOwn(v, r)) return { ok: false, error: `${at}: missing ${r}` };
        }
      }
      const extra = s['additionalProperties'];
      for (const k of Object.keys(v)) {
        if (Object.hasOwn(props, k)) {
          const sub = props[k];
          if (isObj(sub)) {
            const r = this.Check(sub, v[k], `${path}/${k}`);
            if (!r.ok) return r;
          }
        } else if (extra === false) {
          return { ok: false, error: `${at}: unknown property` };
        } else if (isObj(extra)) {
          const r = this.Check(extra, v[k], `${path}/*`);
          if (!r.ok) return r;
        }
      }
    }
    return OK;
  }
}

function typeMatches(t: string, v: unknown): boolean {
  switch (t) {
    case 'string': return typeof v === 'string';
    case 'integer': return typeof v === 'number' && Number.isSafeInteger(v);
    case 'number': return typeof v === 'number' && Number.isFinite(v);
    case 'boolean': return typeof v === 'boolean';
    case 'null': return v === null;
    case 'array': return Array.isArray(v);
    case 'object': return isObj(v);
    default: return false;
  }
}
