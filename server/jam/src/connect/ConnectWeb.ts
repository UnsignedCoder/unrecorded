/**
 * The phone remote (plan 10.10.6, ADR-0203): a small installable web app served at /connect/.
 *
 * A fixed allowlist of files, read once at startup from server/jam/web/connect, served with a strict
 * Content-Security-Policy (no inline script or style, nothing from other origins except artwork
 * from YouTube's image hosts), no framing, no referrer, no MIME sniffing and no caching of
 * anything that could hold a secret (the files hold none: the group secret lives in the phone's
 * IndexedDB and never in a URL). Only GET and HEAD.
 */
import { readFileSync, existsSync } from 'node:fs';
import { createHash } from 'node:crypto';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import type { ServerResponse } from 'node:http';

/** The served files: path under /connect/ -> file name and type. Nothing else exists. */
const FILES: Record<string, { file: string; type: string }> = {
  '': { file: 'index.html', type: 'text/html; charset=utf-8' },
  'app.js': { file: 'app.js', type: 'text/javascript; charset=utf-8' },
  'connect-crypto.js': { file: 'connect-crypto.js', type: 'text/javascript; charset=utf-8' },
  'app.css': { file: 'app.css', type: 'text/css; charset=utf-8' },
  'manifest.webmanifest': { file: 'manifest.webmanifest', type: 'application/manifest+json; charset=utf-8' },
  'icon.svg': { file: 'icon.svg', type: 'image/svg+xml' },
};

/** Artwork hosts the remote may show (the same hosts the app's image provider allows). */
export const CONNECT_IMAGE_HOSTS = ['https://i.ytimg.com', 'https://*.ytimg.com', 'https://*.ggpht.com', 'https://*.googleusercontent.com'];

/** The policy on every response of the remote. */
export const CONNECT_CSP = [
  "default-src 'none'",
  "script-src 'self'",
  "style-src 'self'",
  `img-src 'self' ${CONNECT_IMAGE_HOSTS.join(' ')}`,
  "connect-src 'self'",
  "manifest-src 'self'",
  "base-uri 'none'",
  "form-action 'none'",
  "frame-ancestors 'none'",
  "object-src 'none'",
].join('; ');

/** Security headers of every remote response. */
export function connectWebHeaders(type: string, length: number, etag: string): Record<string, string> {
  return {
    'Content-Type': type,
    'Content-Length': String(length),
    'Content-Security-Policy': CONNECT_CSP,
    'X-Content-Type-Options': 'nosniff',
    'X-Frame-Options': 'DENY',
    'Referrer-Policy': 'no-referrer',
    'Cross-Origin-Opener-Policy': 'same-origin',
    'Cross-Origin-Resource-Policy': 'same-origin',
    'Permissions-Policy': 'camera=(), microphone=(), geolocation=(), payment=(), usb=(), interest-cohort=()',
    'Cache-Control': 'no-cache',
    ETag: etag,
  };
}

function webDir(): string {
  const fromEnv = process.env['JAM_CONNECT_WEB_DIR'];
  if (fromEnv) return fromEnv;
  const here = dirname(fileURLToPath(import.meta.url));
  return join(here, '..', '..', 'web', 'connect');
}

/** The remote's files in memory. */
export class ConnectWeb {
  private readonly Files = new Map<string, { body: Buffer; type: string; etag: string }>();

  constructor(dir: string = webDir()) {
    for (const [path, f] of Object.entries(FILES)) {
      const full = join(dir, f.file);
      if (!existsSync(full)) continue;
      const body = readFileSync(full);
      this.Files.set(path, { body, type: f.type, etag: `"${createHash('sha256').update(body).digest('base64url').slice(0, 16)}"` });
    }
  }

  /** True if the remote's files were found. */
  IsAvailable(): boolean {
    return this.Files.has('');
  }

  /**
   * Serves a path under /connect/ ("" is the page). Returns false if it isn't one of ours, so the
   * caller answers 404.
   */
  Serve(path: string, method: string, ifNoneMatch: string | undefined, res: ServerResponse): boolean {
    const f = this.Files.get(path);
    if (!f) return false;
    const headers = connectWebHeaders(f.type, f.body.length, f.etag);
    if (method !== 'GET' && method !== 'HEAD') {
      res.writeHead(405, { Allow: 'GET, HEAD', 'Content-Length': '0', 'Content-Security-Policy': CONNECT_CSP });
      res.end();
      return true;
    }
    if (ifNoneMatch === f.etag) {
      delete headers['Content-Length'];
      res.writeHead(304, headers);
      res.end();
      return true;
    }
    res.writeHead(200, headers);
    res.end(method === 'HEAD' ? undefined : f.body);
    return true;
  }
}
