/**
 * One-line JSON logs on stdout. Callers pass ids, counts and codes only: never tokens, keys,
 * signatures, display names or chat text (SECURITY.md, M10). String fields are truncated and
 * stripped of control characters so a value can't forge a log line.
 */

type Level = 'debug' | 'info' | 'warn' | 'error';
const ORDER: Record<Level, number> = { debug: 10, info: 20, warn: 30, error: 40 };

let minLevel: Level = (process.env['JAM_LOG_LEVEL'] as Level | undefined) ?? 'info';
if (!(minLevel in ORDER)) minLevel = 'info';

/** Changes the minimum level (tests silence info). */
export function setLogLevel(level: Level): void {
  minLevel = level;
}

/** Writes one log line. */
export function log(level: Level, event: string, fields: Record<string, string | number | boolean | undefined> = {}): void {
  if (ORDER[level] < ORDER[minLevel]) return;
  const out: Record<string, string | number | boolean> = { t: new Date().toISOString(), level, event };
  for (const [k, v] of Object.entries(fields)) {
    if (v === undefined) continue;
    // eslint-disable-next-line no-control-regex
    out[k] = typeof v === 'string' ? v.slice(0, 200).replace(/[\u0000-\u001f\u007f-\u009f\u2028\u2029]/g, '?') : v;
  }
  process.stdout.write(`${JSON.stringify(out)}\n`);
}
