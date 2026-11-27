/**
 * Who a join token admits (M10-46, ADR-0175). The current link admits any key that isn't
 * denylisted. After the host rotates the link, a key the room already admitted can still come back
 * with the token it joined with, for as long as the room lives; a key the room has never admitted
 * needs the current token. Kick removes the key from the admitted set as well as denylisting it.
 *
 * Pure functions over the room record, so the in-memory and Redis stores carry the set the same way
 * (it is part of RoomRecord) and the rules are unit-tested without sockets.
 */
import type { RoomRecord } from '../store/StateStore.ts';
import { ADMITTED_MAX } from '../store/StateStore.ts';
import { hashEquals, hashSecret } from '../util/crypto.ts';

/**
 * True if the presented join token (as its SHA-256 hex) admits the key with participant id pid:
 * it is the current token, or the token this key was admitted with. Constant-time compares.
 */
export function admitsJoinToken(room: Pick<RoomRecord, 'joinToken' | 'admitted'>, pid: string, presentedHash: string): boolean {
  if (hashEquals(presentedHash, hashSecret(room.joinToken))) return true;
  const known = room.admitted.find((a) => a.id === pid);
  return known !== undefined && hashEquals(presentedHash, known.joinTokenHash);
}

/**
 * Records (or refreshes) that pid was admitted with the token whose hash is joinTokenHash: most
 * recent last. Beyond max, the least recently admitted key that isn't in the room right now is
 * dropped (it then needs the current link, as before M10-46).
 */
export function rememberAdmitted(room: Pick<RoomRecord, 'admitted' | 'participants'>, pid: string, joinTokenHash: string, max = ADMITTED_MAX): void {
  const i = room.admitted.findIndex((a) => a.id === pid);
  if (i >= 0) {
    if (i === room.admitted.length - 1 && room.admitted[i]!.joinTokenHash === joinTokenHash) return;
    room.admitted.splice(i, 1);
  }
  room.admitted.push({ id: pid, joinTokenHash });
  if (room.admitted.length <= max) return;
  const present = new Set(room.participants.map((p) => p.id));
  while (room.admitted.length > max) {
    const j = room.admitted.findIndex((a) => !present.has(a.id));
    room.admitted.splice(j >= 0 ? j : 0, 1);
  }
}

/** Forgets pid (kick): no readmission with an old link, even after the denylist forgets the key. */
export function forgetAdmitted(room: Pick<RoomRecord, 'admitted'>, pid: string): void {
  room.admitted = room.admitted.filter((a) => a.id !== pid);
}
