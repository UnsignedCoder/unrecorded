/**
 * Dev-stack TLS for Redis and Sentinel (M11-26, ADR-0176): a throwaway CA, one server certificate
 * for every Redis and Sentinel node, and one client certificate for the app roles (mTLS).
 *
 *   node deploy/make-tls.ts            # writes deploy/secrets/tls/ (gitignored) if missing or expiring
 *   node deploy/make-tls.ts --force    # always new ones
 *
 * node:crypto makes keys and signatures but has no API that builds X.509 certificates, and none of
 * the pinned images ships the openssl CLI, so the certificates are DER-encoded here (about 120
 * lines; RFC 5280 profile: v3, ECDSA P-256 with SHA-256, basicConstraints, keyUsage, extKeyUsage,
 * subjectAltName, key identifiers). No dependency, and no host tool. The CA private key is never
 * written to disk: nobody can mint further certificates from these files; a new run makes a new CA.
 *
 * Production certificates come from the host's own PKI instead (JAM_OPERATIONS.md, "Redis TLS").
 */
import { createHash, generateKeyPairSync, randomBytes, sign, X509Certificate, type KeyObject } from 'node:crypto';
import { chmodSync, existsSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { isIP } from 'node:net';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

// ---------------------------------------------------------------------------------------------
// Minimal DER encoder (only what a certificate needs)
// ---------------------------------------------------------------------------------------------

function tlv(tag: number, content: Buffer): Buffer {
  const n = content.length;
  let len: Buffer;
  if (n < 0x80) len = Buffer.from([n]);
  else {
    const bytes: number[] = [];
    for (let v = n; v > 0; v = Math.floor(v / 256)) bytes.unshift(v & 0xff);
    len = Buffer.from([0x80 | bytes.length, ...bytes]);
  }
  return Buffer.concat([Buffer.from([tag]), len, content]);
}

const seq = (...items: Buffer[]): Buffer => tlv(0x30, Buffer.concat(items));
const set = (...items: Buffer[]): Buffer => tlv(0x31, Buffer.concat(items));
const octets = (b: Buffer): Buffer => tlv(0x04, b);
const utf8 = (s: string): Buffer => tlv(0x0c, Buffer.from(s, 'utf8'));
const bool = (v: boolean): Buffer => tlv(0x01, Buffer.from([v ? 0xff : 0x00]));
const explicit = (n: number, inner: Buffer): Buffer => tlv(0xa0 | n, inner);
/** BIT STRING with the given number of unused trailing bits in the last byte. */
const bits = (b: Buffer, unused = 0): Buffer => tlv(0x03, Buffer.concat([Buffer.from([unused]), b]));

/** INTEGER from unsigned big-endian bytes (a leading zero keeps it positive). */
function uint(b: Buffer): Buffer {
  let i = 0;
  while (i < b.length - 1 && b[i] === 0) i++;
  const v = b.subarray(i);
  return tlv(0x02, v[0]! & 0x80 ? Buffer.concat([Buffer.from([0]), v]) : v);
}

function oid(dotted: string): Buffer {
  const parts = dotted.split('.').map(Number);
  const out: number[] = [40 * parts[0]! + parts[1]!];
  for (const p of parts.slice(2)) {
    const chunk: number[] = [p & 0x7f];
    for (let v = Math.floor(p / 128); v > 0; v = Math.floor(v / 128)) chunk.unshift(0x80 | (v & 0x7f));
    out.push(...chunk);
  }
  return tlv(0x06, Buffer.from(out));
}

/** UTCTime before 2050, GeneralizedTime after (RFC 5280 4.1.2.5). */
function time(d: Date): Buffer {
  const iso = d.toISOString().replace(/[-:T]/g, '').slice(0, 14); // YYYYMMDDHHMMSS
  return d.getUTCFullYear() < 2050 ? tlv(0x17, Buffer.from(`${iso.slice(2)}Z`)) : tlv(0x18, Buffer.from(`${iso}Z`));
}

const OID = {
  ecdsaSha256: '1.2.840.10045.4.3.2',
  cn: '2.5.4.3',
  org: '2.5.4.10',
  basicConstraints: '2.5.29.19',
  keyUsage: '2.5.29.15',
  extKeyUsage: '2.5.29.37',
  subjectAltName: '2.5.29.17',
  subjectKeyId: '2.5.29.14',
  authorityKeyId: '2.5.29.35',
  serverAuth: '1.3.6.1.5.5.7.3.1',
  clientAuth: '1.3.6.1.5.5.7.3.2',
};

const name = (cn: string): Buffer => seq(set(seq(oid(OID.org), utf8('Unrecorded Jam dev'))), set(seq(oid(OID.cn), utf8(cn))));
const ext = (id: string, critical: boolean, value: Buffer): Buffer => seq(oid(id), ...(critical ? [bool(true)] : []), octets(value));

function san(names: string[]): Buffer {
  return seq(...names.map((n) => {
    if (isIP(n) === 4) return tlv(0x87, Buffer.from(n.split('.').map(Number)));
    if (isIP(n) !== 0) throw new Error(`only IPv4 SANs are supported: ${n}`);
    return tlv(0x82, Buffer.from(n, 'ascii'));
  }));
}

function keyId(pub: KeyObject): Buffer {
  return createHash('sha1').update(pub.export({ type: 'spki', format: 'der' })).digest();
}

/** What one certificate says. */
interface CertSpec {
  subject: string;
  bCa: boolean;
  usage: Array<'serverAuth' | 'clientAuth'>;
  altNames: string[];
  days: number;
}

/** Builds and signs one certificate; returns PEM. */
function issue(spec: CertSpec, pub: KeyObject, issuer: { name: string; key: KeyObject; pub: KeyObject }): string {
  const now = Date.now();
  const serial = randomBytes(16);
  serial[0] = serial[0]! & 0x7f;
  const exts: Buffer[] = [
    // CA: pathLen 0 (it signs leaves only). Leaf: an empty sequence (cA defaults to false).
    ext(OID.basicConstraints, true, spec.bCa ? seq(bool(true), uint(Buffer.from([0]))) : seq()),
    // CA: keyCertSign + cRLSign (bits 5, 6). Leaf: digitalSignature (bit 0).
    ext(OID.keyUsage, true, spec.bCa ? bits(Buffer.from([0x06]), 1) : bits(Buffer.from([0x80]), 7)),
    ext(OID.subjectKeyId, false, octets(keyId(pub))),
    ext(OID.authorityKeyId, false, seq(tlv(0x80, keyId(issuer.pub)))),
  ];
  if (spec.usage.length > 0) exts.push(ext(OID.extKeyUsage, false, seq(...spec.usage.map((u) => oid(OID[u])))));
  if (spec.altNames.length > 0) exts.push(ext(OID.subjectAltName, false, san(spec.altNames)));
  const alg = seq(oid(OID.ecdsaSha256));
  const tbs = seq(
    explicit(0, uint(Buffer.from([2]))), // v3
    uint(serial),
    alg,
    name(issuer.name),
    seq(time(new Date(now - 5 * 60 * 1000)), time(new Date(now + spec.days * 86400 * 1000))),
    name(spec.subject),
    pub.export({ type: 'spki', format: 'der' }),
    explicit(3, seq(...exts)),
  );
  const der = seq(tbs, alg, bits(sign('sha256', tbs, issuer.key)));
  return `-----BEGIN CERTIFICATE-----\n${der.toString('base64').replace(/(.{64})/g, '$1\n').replace(/\n$/, '')}\n-----END CERTIFICATE-----\n`;
}

const ec = (): { publicKey: KeyObject; privateKey: KeyObject } => generateKeyPairSync('ec', { namedCurve: 'P-256' });
const pemKey = (k: KeyObject): string => k.export({ type: 'pkcs8', format: 'pem' }) as string;

/** The dev stack's Redis and Sentinel names and static addresses (compose.yaml). */
export const DEV_SERVER_NAMES = [
  'redis-primary', 'redis-replica', 'sentinel-1', 'sentinel-2', 'sentinel-3', 'localhost',
  '172.30.99.10', '172.30.99.11', '172.30.99.21', '172.30.99.22', '172.30.99.23', '127.0.0.1',
];

/** PEM files of a dev PKI. */
export interface DevPki {
  ca: string;
  serverCert: string;
  serverKey: string;
  clientCert: string;
  clientKey: string;
}

/**
 * A fresh CA, a server certificate (serverAuth + clientAuth: Redis presents it to replicas and
 * Sentinels too) for serverNames, and a client certificate for the app roles.
 */
export function makeDevPki(serverNames: string[] = DEV_SERVER_NAMES, days = 30): DevPki {
  const ca = ec();
  const issuer = { name: 'Unrecorded Jam dev CA', key: ca.privateKey, pub: ca.publicKey };
  const caCert = issue({ subject: issuer.name, bCa: true, usage: [], altNames: [], days }, ca.publicKey, issuer);
  const server = ec();
  const serverCert = issue({ subject: 'jam-redis', bCa: false, usage: ['serverAuth', 'clientAuth'], altNames: serverNames, days }, server.publicKey, issuer);
  const client = ec();
  const clientCert = issue({ subject: 'jam-app', bCa: false, usage: ['clientAuth'], altNames: [], days }, client.publicKey, issuer);
  return { ca: caCert, serverCert, serverKey: pemKey(server.privateKey), clientCert, clientKey: pemKey(client.privateKey) };
}

/** File names inside the TLS directory (compose.yaml mounts them as secrets). */
export const TLS_FILES: Record<keyof DevPki, string> = {
  ca: 'ca.crt',
  serverCert: 'redis-server.crt',
  serverKey: 'redis-server.key',
  clientCert: 'jam-client.crt',
  clientKey: 'jam-client.key',
};

/** Writes a PKI into dir (mode 0600); returns the file paths. */
export function writeDevPki(dir: string, pki: DevPki): Record<keyof DevPki, string> {
  mkdirSync(dir, { recursive: true });
  const out = {} as Record<keyof DevPki, string>;
  for (const k of Object.keys(TLS_FILES) as Array<keyof DevPki>) {
    const f = join(dir, TLS_FILES[k]);
    writeFileSync(f, pki[k], { mode: 0o600 });
    try {
      chmodSync(f, 0o600);
    } catch {
      // Windows: the profile's NTFS ACLs apply
    }
    out[k] = f;
  }
  return out;
}

/** True if dir holds a complete PKI whose certificates are valid for at least another week. */
export function devPkiIsCurrent(dir: string): boolean {
  try {
    for (const f of Object.values(TLS_FILES)) if (!existsSync(join(dir, f))) return false;
    const weekAhead = Date.now() + 7 * 86400 * 1000;
    for (const f of [TLS_FILES.ca, TLS_FILES.serverCert, TLS_FILES.clientCert]) {
      if (new Date(new X509Certificate(readFileSync(join(dir, f))).validTo).getTime() < weekAhead) return false;
    }
    return true;
  } catch {
    return false;
  }
}

/** deploy/secrets/tls next to this file. */
export const DEV_TLS_DIR = join(dirname(fileURLToPath(import.meta.url)), 'secrets', 'tls');

/** Creates the dev PKI unless a current one exists. */
export function ensureDevPki(dir = DEV_TLS_DIR, bForce = false): boolean {
  if (!bForce && devPkiIsCurrent(dir)) return false;
  writeDevPki(dir, makeDevPki());
  return true;
}

const self = fileURLToPath(import.meta.url);
if (process.argv[1] && resolve(process.argv[1]).toLowerCase() === self.toLowerCase()) {
  const made = ensureDevPki(DEV_TLS_DIR, process.argv.includes('--force'));
  console.log(made ? `created the dev Redis TLS files in ${DEV_TLS_DIR}` : 'dev Redis TLS files are current');
}
