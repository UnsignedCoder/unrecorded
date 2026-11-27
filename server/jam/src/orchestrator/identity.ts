/**
 * Cleaning of self-asserted, user-visible text (ADR-0063): display names, chat, room names,
 * track metadata, plus the image-host allowlist.
 */

/** Hosts whose images we pass on: YouTube's image CDNs. Exact suffix match on a dot boundary. */
const IMAGE_HOST_SUFFIXES = ['ytimg.com', 'ggpht.com'];

/**
 * Removes C0/C1 controls, bidi overrides and isolates, zero-width characters used for spoofing,
 * and the BOM; NFC-normalises; collapses whitespace runs and trims. `allowNewlines` keeps line
 * breaks (at most one blank line) for chat.
 */
export function cleanText(input: string, maxCodePoints: number, allowNewlines = false): string {
  let s = input.normalize('NFC');
  // eslint-disable-next-line no-control-regex
  s = s.replace(allowNewlines ? /[\u0000-\u0009\u000b-\u001f\u007f-\u009f]/gu : /[\u0000-\u001f\u007f-\u009f]/gu, ' ');
  // Zero-width space/non-joiner, LRM/RLM, bidi embeddings, overrides and isolates, invisible
  // operators, BOM, interlinear annotations. U+200D (ZWJ) stays: emoji sequences need it.
  s = s.replace(/[\u200b\u200c\u200e\u200f\u202a-\u202e\u2060-\u2064\u2066-\u2069\ufeff\ufff9-\ufffb]/gu, '');
  s = s.replace(allowNewlines ? /[^\S\n]+/gu : /\s+/gu, ' ');
  if (allowNewlines) s = s.replace(/\n{3,}/g, '\n\n');
  s = s.trim();
  const cps = Array.from(s);
  return cps.length > maxCodePoints ? cps.slice(0, maxCodePoints).join('').trim() : s;
}

/** Returns the URL if it is https on an allowlisted image host with no tricks, else undefined. */
export function allowImageUrl(raw: string | undefined): string | undefined {
  if (raw === undefined || raw.length > 512) return undefined;
  let u: URL;
  try {
    u = new URL(raw);
  } catch {
    return undefined;
  }
  if (u.protocol !== 'https:' || u.username !== '' || u.password !== '' || u.port !== '') return undefined;
  const host = u.hostname.toLowerCase();
  const ok = IMAGE_HOST_SUFFIXES.some((sfx) => host === sfx || host.endsWith(`.${sfx}`));
  if (!ok) return undefined;
  // Re-serialise so what we store is what URL parsing understood (no backslashes, no raw spaces).
  const out = u.toString();
  return out.length <= 512 ? out : undefined;
}

/** Returns the channel id if it has the YouTube shape, else undefined. */
export function allowChannelId(raw: string | undefined): string | undefined {
  return raw !== undefined && /^UC[A-Za-z0-9_-]{22}$/.test(raw) ? raw : undefined;
}
