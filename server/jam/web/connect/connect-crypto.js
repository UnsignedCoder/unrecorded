// Unrecorded Connect crypto (ADR-0201, docs/jam/CONNECT.md "Keys and boxes"), WebCrypto only.
//
// One file, used as-is by the phone remote in the browser and by the server's integration tests in
// Node (globalThis.crypto.subtle is the same API), so the remote, the tests and the C++ engine
// (engine/*/Connect/ConnectCrypto) are checked against each other.
//
// - Group secret G: 32 random bytes, made by the first device, handed to new devices only inside a
//   pairing box. Never sent in the clear, never in a URL.
// - Group token T = HKDF-SHA256(G, salt "", info "unrecorded-connect-v1 token"), sent in hello;
//   the server keeps group_id = SHA-256("unrecorded-connect-gid\n" + T)[0..16] only.
// - Box key K = HKDF-SHA256(G, salt "", info "unrecorded-connect-v1 box"): AES-256-GCM, random
//   12-byte nonces, AAD "unrecorded-connect-box-v1\n{group_id}\n{from}\n{to or *}".
// - Pairing: X25519 between two ephemeral keys, the new device committing to its key first; the
//   pairing key and the 6-digit check code come from HKDF over the shared secret, salted with the
//   transcript hash.

const subtle = globalThis.crypto.subtle;
const enc = new TextEncoder();
const dec = new TextDecoder('utf-8', { fatal: true });

/** base64url without padding. */
export function b64url(bytes) {
  const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  let bin = '';
  for (let i = 0; i < u8.length; i++) bin += String.fromCharCode(u8[i]);
  return btoa(bin).replace(/\+/g, '-').replace(/\//g, '_').replace(/=+$/, '');
}

/** Decodes strict base64url (no padding); throws on anything else. */
export function unb64url(text) {
  if (typeof text !== 'string' || !/^[A-Za-z0-9_-]*$/.test(text) || text.length % 4 === 1) throw new Error('bad base64url');
  const bin = atob(text.replace(/-/g, '+').replace(/_/g, '/') + '==='.slice((text.length + 3) % 4));
  const out = new Uint8Array(bin.length);
  for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
  if (b64url(out) !== text) throw new Error('non-canonical base64url');
  return out;
}

function concat(...parts) {
  const n = parts.reduce((a, p) => a + p.length, 0);
  const out = new Uint8Array(n);
  let o = 0;
  for (const p of parts) {
    out.set(p, o);
    o += p.length;
  }
  return out;
}

export async function sha256(bytes) {
  return new Uint8Array(await subtle.digest('SHA-256', bytes));
}

/** HKDF-SHA256 (RFC 5869) to `length` bytes. */
export async function hkdf(ikm, salt, info, length) {
  const key = await subtle.importKey('raw', ikm, 'HKDF', false, ['deriveBits']);
  return new Uint8Array(await subtle.deriveBits({ name: 'HKDF', hash: 'SHA-256', salt, info: enc.encode(info) }, key, length * 8));
}

export function randomBytes(n) {
  return globalThis.crypto.getRandomValues(new Uint8Array(n));
}

/** A new group secret (32 bytes). */
export function newGroupSecret() {
  return randomBytes(32);
}

/** What a device derives from the group secret. */
export async function deriveGroup(secret) {
  if (!(secret instanceof Uint8Array) || secret.length !== 32) throw new Error('group secret must be 32 bytes');
  const empty = new Uint8Array(0);
  const token = b64url(await hkdf(secret, empty, 'unrecorded-connect-v1 token', 32));
  const boxKeyBytes = await hkdf(secret, empty, 'unrecorded-connect-v1 box', 32);
  const boxKey = await subtle.importKey('raw', boxKeyBytes, 'AES-GCM', false, ['encrypt', 'decrypt']);
  const groupId = b64url((await sha256(enc.encode(`unrecorded-connect-gid\n${token}`))).subarray(0, 16));
  return { token, boxKey, groupId };
}

/** The server's device id for a key in a group (it computes the same). */
export async function deviceIdFor(groupId, publicKeyB64) {
  return b64url((await sha256(enc.encode(`connect-did\n${groupId}\n${publicKeyB64}`))).subarray(0, 16));
}

/** The AAD of a group box. */
export function boxAad(groupId, from, to) {
  return `unrecorded-connect-box-v1\n${groupId}\n${from}\n${to ?? '*'}`;
}

/** Seals a UTF-8 string: {n, c} (SealedBox). */
export async function seal(key, aad, plaintext) {
  const nonce = randomBytes(12);
  const c = new Uint8Array(await subtle.encrypt({ name: 'AES-GCM', iv: nonce, additionalData: enc.encode(aad), tagLength: 128 }, key, enc.encode(plaintext)));
  return { n: b64url(nonce), c: b64url(c) };
}

/** Opens a SealedBox to its UTF-8 string; throws if anything was changed. */
export async function open(key, aad, box) {
  const nonce = unb64url(box.n);
  if (nonce.length !== 12) throw new Error('bad nonce');
  const p = await subtle.decrypt({ name: 'AES-GCM', iv: nonce, additionalData: enc.encode(aad), tagLength: 128 }, key, unb64url(box.c));
  return dec.decode(p);
}

/** An AES-GCM key from 32 raw bytes (the pairing key). */
export async function aesKey(raw) {
  return subtle.importKey('raw', raw, 'AES-GCM', false, ['encrypt', 'decrypt']);
}

// --- device key (Ed25519) ---

/** A new Ed25519 device key. extractable=false keeps the private half inside WebCrypto. */
export async function newDeviceKey(extractable = false) {
  const pair = await subtle.generateKey({ name: 'Ed25519' }, extractable, ['sign', 'verify']);
  const publicKey = b64url(await subtle.exportKey('raw', pair.publicKey));
  return { privateKey: pair.privateKey, publicKey };
}

/** The bytes hello signs. */
export function helloInput(nonce, publicKeyB64) {
  return enc.encode(`unrecorded-connect-v1\nhello\n${nonce}\n${publicKeyB64}`);
}

export async function signHello(privateKey, nonce, publicKeyB64) {
  return b64url(await subtle.sign({ name: 'Ed25519' }, privateKey, helloInput(nonce, publicKeyB64)));
}

// --- pairing ---

/** An ephemeral X25519 key pair: {privateKey, publicRaw (Uint8Array 32), publicKey (b64url)}. */
export async function newPairKey() {
  const pair = await subtle.generateKey({ name: 'X25519' }, false, ['deriveBits']);
  const publicRaw = new Uint8Array(await subtle.exportKey('raw', pair.publicKey));
  return { privateKey: pair.privateKey, publicRaw, publicKey: b64url(publicRaw) };
}

/** The new device's commitment to its key and nonce. */
export async function commitment(publicRaw, nonce) {
  return b64url(await sha256(concat(enc.encode('unrecorded-connect-commit-v1\n'), publicRaw, nonce)));
}

/** The X25519 shared secret; refuses an all-zero result (a low-order peer key). */
export async function sharedSecret(privateKey, peerPublicB64) {
  const peerRaw = unb64url(peerPublicB64);
  if (peerRaw.length !== 32) throw new Error('bad peer key');
  const peer = await subtle.importKey('raw', peerRaw, { name: 'X25519' }, false, []);
  const s = new Uint8Array(await subtle.deriveBits({ name: 'X25519', public: peer }, privateKey, 256));
  if (s.every((b) => b === 0)) throw new Error('low-order key');
  return s;
}

/**
 * The pairing key and check code. inviterPub/joinerPub are the raw keys, joinerNonce the 16 bytes
 * the new device committed to, pairId the server's id for the attempt.
 */
export async function pairSecrets(shared, pairId, inviterPub, joinerPub, joinerNonce) {
  const th = await sha256(concat(enc.encode(`unrecorded-connect-pair-v1\n${pairId}\n`), inviterPub, joinerPub, joinerNonce));
  const key = await aesKey(await hkdf(shared, th, 'unrecorded-connect-v1 pair key', 32));
  const s = await hkdf(shared, th, 'unrecorded-connect-v1 sas', 4);
  const n = ((s[0] << 24) >>> 0) + (s[1] << 16) + (s[2] << 8) + s[3];
  return { key, sas: String(n % 1000000).padStart(6, '0') };
}

export const PAIR_INFO_AAD = 'unrecorded-connect-pair-info-v1';
export const PAIR_GRANT_AAD = 'unrecorded-connect-pair-grant-v1';

// --- envelopes (replay guard) ---

/** Builds one plaintext envelope (connect_e2e.schema.json Envelope). */
export function envelope(boot, n, t, kind, body) {
  return JSON.stringify({ v: 1, boot, n, t: Math.max(0, Math.floor(t)), kind, body });
}

/** A new boot id (8 random bytes). */
export function newBootId() {
  return b64url(randomBytes(8));
}

/**
 * Replay guard for one receiver: accept(from, env, serverNow) is false for an old counter of the
 * same boot, a boot that sender has already moved on from, or a timestamp more than 60 s off.
 * (The same rules as the engine's ConnectReplayGuard.)
 */
export class ReplayGuard {
  constructor() {
    this.Last = new Map();
  }

  accept(from, env, serverNowMs) {
    if (Math.abs(env.t - serverNowMs) > 60000) return false;
    let s = this.Last.get(from);
    if (!s) {
      s = { boot: '', n: 0, old: [] };
      this.Last.set(from, s);
    }
    if (s.boot === env.boot) {
      if (env.n <= s.n) return false;
      s.n = env.n;
      return true;
    }
    if (s.old.includes(env.boot)) return false;
    if (s.boot) {
      s.old.push(s.boot);
      if (s.old.length > 8) s.old.shift();
    }
    s.boot = env.boot;
    s.n = env.n;
    return true;
  }
}

/** Pairing codes: Crockford base32, 8 characters, read forgivingly (O->0, I/L->1, spaces, dashes). */
export function normaliseCode(text) {
  const t = String(text).toUpperCase().replace(/[\s-]/g, '').replace(/O/g, '0').replace(/[IL]/g, '1');
  return /^[0-9ABCDEFGHJKMNPQRSTVWXYZ]{8}$/.test(t) ? t : null;
}
