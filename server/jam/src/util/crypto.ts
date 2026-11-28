/**
 * Random tokens, hashing and Ed25519 verification with node:crypto only.
 */
import { randomBytes, createHash, createPublicKey, verify, timingSafeEqual } from 'node:crypto';

/** 128-bit random id, base64url (22 chars): session ids and join tokens. */
export function randomId(): string {
  return randomBytes(16).toString('base64url');
}

/** 256-bit random secret, base64url (43 chars): host and participant tokens, nonces. */
export function randomSecret(): string {
  return randomBytes(32).toString('base64url');
}

/** SHA-256 hex of a secret; only hashes of tokens are stored. */
export function hashSecret(secret: string): string {
  return createHash('sha256').update(secret, 'utf8').digest('hex');
}

/** Constant-time comparison of two hex hashes of equal length. */
export function hashEquals(a: string, b: string): boolean {
  if (a.length !== b.length) return false;
  return timingSafeEqual(Buffer.from(a, 'utf8'), Buffer.from(b, 'utf8'));
}

/** Participant id: base64url of the first 16 bytes of SHA-256("jam-pid\n" + session + "\n" + key). */
export function participantIdFor(sessionId: string, publicKeyB64: string): string {
  return createHash('sha256').update(`jam-pid\n${sessionId}\n${publicKeyB64}`, 'utf8').digest().subarray(0, 16).toString('base64url');
}

/** The exact bytes a hello signature covers. */
export function helloSigningInput(sessionId: string, nonce: string, publicKeyB64: string): Buffer {
  return Buffer.from(`unrecorded-jam-v1\nhello\n${sessionId}\n${nonce}\n${publicKeyB64}`, 'utf8');
}

/** Decodes strict, canonical base64url of an exact byte length, or null. */
function decodeB64url(s: string, bytes: number): Buffer | null {
  if (!/^[A-Za-z0-9_-]+$/.test(s)) return null;
  const buf = Buffer.from(s, 'base64url');
  if (buf.length !== bytes || buf.toString('base64url') !== s) return null;
  return buf;
}

/** Verifies an Ed25519 signature over data. Never throws. */
export function verifyEd25519(publicKeyB64: string, signatureB64: string, data: Buffer): boolean {
  const raw = decodeB64url(publicKeyB64, 32);
  const sig = decodeB64url(signatureB64, 64);
  if (!raw || !sig) return false;
  try {
    const key = createPublicKey({ key: { kty: 'OKP', crv: 'Ed25519', x: publicKeyB64 }, format: 'jwk' });
    return verify(null, data, key, sig);
  } catch {
    return false;
  }
}

// --- Unrecorded Connect (ADR-0200, docs/jam/CONNECT.md) ---

/** The group id the server keeps for a group token: base64url of the first 16 bytes of SHA-256("unrecorded-connect-gid\n" + token). */
export function connectGroupIdFor(groupToken: string): string {
  return createHash('sha256').update(`unrecorded-connect-gid\n${groupToken}`, 'utf8').digest().subarray(0, 16).toString('base64url');
}

/** A device id in a group: base64url of the first 16 bytes of SHA-256("connect-did\n" + group_id + "\n" + key). */
export function connectDeviceIdFor(groupId: string, publicKeyB64: string): string {
  return createHash('sha256').update(`connect-did\n${groupId}\n${publicKeyB64}`, 'utf8').digest().subarray(0, 16).toString('base64url');
}

/** The exact bytes a Connect hello signature covers (domain-separated from the Jam hello). */
export function connectHelloSigningInput(nonce: string, publicKeyB64: string): Buffer {
  return Buffer.from(`unrecorded-connect-v1\nhello\n${nonce}\n${publicKeyB64}`, 'utf8');
}

/** Crockford base32 without I, L, O, U: what pairing codes are made of. */
export const PAIR_CODE_ALPHABET = '0123456789ABCDEFGHJKMNPQRSTVWXYZ';

/** A fresh 8-character pairing code: 40 random bits, 5 per character. */
export function randomPairCode(): string {
  const bytes = randomBytes(5);
  let bits = 0n;
  for (const b of bytes) bits = (bits << 8n) | BigInt(b);
  let out = '';
  for (let i = 7; i >= 0; i--) out += PAIR_CODE_ALPHABET[Number((bits >> BigInt(i * 5)) & 31n)];
  return out;
}
