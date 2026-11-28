/**
 * The server's own identity (ADR-0190, JAM_PROTOCOL.md "Server authentication"): an Ed25519 key
 * generated on the server, whose public half is pinned in the app. A client with a pinned key asks
 * for a signature over its own fresh nonce (POST /v1/server-auth, then server_auth on the socket)
 * before it sends anything personal, so a stranger who later gets one of our IP addresses, and a
 * valid certificate for it, still can't pass as this server.
 *
 * The signature also covers the SHA-256 of every TLS leaf certificate the front end (Caddy) may be
 * serving right now, read from its certificate storage. The client compares that list with the
 * certificate it actually received, so a relay that forwards the client's nonce to the real server
 * over a second TLS connection is caught too (channel binding).
 *
 * The private key is read once from a PEM file and lives only in this object: never logged, never
 * sent, never written anywhere.
 */
import { createHash, createPrivateKey, createPublicKey, sign, X509Certificate, type KeyObject } from 'node:crypto';
import { readFileSync, readdirSync, statSync } from 'node:fs';
import { join } from 'node:path';
import type { ServerProof } from '../../../../protocol/jam/generated/jam-types.ts';

/** The domain-separation prefix of every server signature (distinct from the client hello's). */
export const SERVER_AUTH_PREFIX = 'unrecorded-jam-server-auth-v1';

/** Where a proof is used: the REST pre-flight (no room yet), a room's socket, or an Unrecorded Connect socket (ADR-0200, session id ""). */
export type ServerAuthContext = 'rest' | 'ws' | 'connect';

/** At most this many certificate hashes go into one proof (schema maxItems). */
const MAX_CERTS = 4;

/**
 * The exact bytes a server proof signs (UTF-8, `\n` = 0x0A):
 * `unrecorded-jam-server-auth-v1\n{context}\n{server_id}\n{session_id}\n{nonce}\n{cert,cert,...}`.
 * Every field has a restricted alphabet without `\n` or `,` (schema patterns), so the encoding is
 * unambiguous.
 */
export function serverAuthSigningInput(context: ServerAuthContext, serverId: string, sessionId: string, nonce: string, certs: readonly string[]): Buffer {
  return Buffer.from(`${SERVER_AUTH_PREFIX}\n${context}\n${serverId}\n${sessionId}\n${nonce}\n${certs.join(',')}`, 'utf8');
}

/** Short public fingerprint of a raw public key (base64url): the first 16 hex digits of its SHA-256, in groups of 4. */
export function keyFingerprint(publicKeyB64: string): string {
  const hex = createHash('sha256').update(Buffer.from(publicKeyB64, 'base64url')).digest('hex').slice(0, 16);
  return hex.match(/.{4}/g)!.join(' ');
}

/**
 * The TLS leaf certificates under a directory (Caddy's `certificates` folder, mounted read-only):
 * every `*.crt` file's first PEM block, hashed over its DER. Rescanned at most every `rescanMs`,
 * and a hash stays listed for `keepMs` after its file changed, so a client that connected just
 * before a renewal still finds the certificate it got.
 */
export class TlsCertSource {
  private readonly Dir: string;
  private readonly RescanMs: number;
  private readonly KeepMs: number;
  /** hash -> last time it was seen on disk (ms). */
  private readonly Seen = new Map<string, number>();
  private LastScanMs = -Infinity;

  constructor(dir: string, rescanMs = 30_000, keepMs = 24 * 3600_000) {
    this.Dir = dir;
    this.RescanMs = rescanMs;
    this.KeepMs = keepMs;
  }

  /** Current hashes, most recently seen first (at most 4). Never throws. */
  Hashes(nowMs = Date.now()): string[] {
    if (nowMs - this.LastScanMs >= this.RescanMs) {
      this.LastScanMs = nowMs;
      for (const h of this.Scan(nowMs)) this.Seen.set(h, nowMs);
    }
    for (const [h, at] of this.Seen) if (nowMs - at > this.KeepMs) this.Seen.delete(h);
    return [...this.Seen.entries()].sort((a, b) => b[1] - a[1] || (a[0] < b[0] ? -1 : 1)).slice(0, MAX_CERTS).map(([h]) => h);
  }

  /** Hashes of the valid certificates on disk now. */
  private Scan(nowMs: number): string[] {
    const out: string[] = [];
    const walk = (dir: string, depth: number): void => {
      if (depth > 4) return;
      let entries: string[];
      try {
        entries = readdirSync(dir);
      } catch {
        return;
      }
      for (const name of entries) {
        const p = join(dir, name);
        let isDir = false;
        try {
          const st = statSync(p);
          isDir = st.isDirectory();
          if (!isDir && (!name.endsWith('.crt') || st.size > 64 * 1024)) continue;
        } catch {
          continue;
        }
        if (isDir) {
          walk(p, depth + 1);
          continue;
        }
        try {
          const pem = readFileSync(p, 'utf8');
          const m = /-----BEGIN CERTIFICATE-----[\s\S]+?-----END CERTIFICATE-----/.exec(pem);
          if (!m) continue;
          const cert = new X509Certificate(m[0]);
          if (Date.parse(cert.validTo) <= nowMs) continue;
          out.push(createHash('sha256').update(cert.raw).digest('hex'));
        } catch {
          // Not a certificate we can read: ignore it.
        }
      }
    };
    walk(this.Dir, 0);
    return out;
  }
}

/** This server's signing identity. */
export class ServerIdentity {
  /** The id the app knows this server by ("eu-1"); part of every signature. */
  readonly ServerId: string;
  /** Raw public key, base64url (43 characters). */
  readonly PublicKey: string;
  private readonly Key: KeyObject;
  private readonly Certs: TlsCertSource | null;

  constructor(key: KeyObject, serverId: string, certs: TlsCertSource | null = null) {
    if (key.type !== 'private' || key.asymmetricKeyType !== 'ed25519') throw new Error('the server identity key must be an Ed25519 private key');
    if (!/^[a-z0-9-]{1,32}$/.test(serverId)) throw new Error('the server id must be 1 to 32 of a-z, 0-9, -');
    this.Key = key;
    this.ServerId = serverId;
    this.Certs = certs;
    const jwk = createPublicKey(key).export({ format: 'jwk' });
    if (typeof jwk.x !== 'string' || jwk.x.length !== 43) throw new Error('unexpected Ed25519 public key encoding');
    this.PublicKey = jwk.x;
  }

  /** Loads a PKCS#8 PEM private key (`openssl genpkey -algorithm ed25519`). */
  static FromPemFile(path: string, serverId: string, certDir?: string): ServerIdentity {
    const key = createPrivateKey({ key: readFileSync(path, 'utf8'), format: 'pem' });
    return new ServerIdentity(key, serverId, certDir ? new TlsCertSource(certDir) : null);
  }

  /** Public fingerprint for logs and the runbook. */
  Fingerprint(): string {
    return keyFingerprint(this.PublicKey);
  }

  /** The certificate hashes a proof would carry right now. */
  CertHashes(): string[] {
    return this.Certs?.Hashes() ?? [];
  }

  /** Signs the client's nonce for one context (REST pre-flight, or one room's socket). */
  Prove(context: ServerAuthContext, sessionId: string, nonce: string): ServerProof {
    const certs = this.CertHashes();
    const signature = sign(null, serverAuthSigningInput(context, this.ServerId, sessionId, nonce, certs), this.Key).toString('base64url');
    return { server_id: this.ServerId, public_key: this.PublicKey, tls_cert_sha256: certs, signature };
  }
}
