/**
 * Room state persistence. Phase 10: in memory. Phase 11: Redis (JAM_SERVER.md key table), so the
 * interface is async and works on whole records the orchestrator owns while it holds the room lock.
 */
import type { ChatMessage, Playback, QueueItem } from '../../../../protocol/jam/generated/jam-types.ts';

/** A participant currently in the room. */
export interface ParticipantRecord {
  id: string;
  publicKey: string;
  displayName: string;
  avatarUrl?: string;
  channelId?: string;
  /** First time this key joined the room (failover picks the earliest). */
  joinedAtMs: number;
  /** The gateway connection that speaks for this participant. */
  connId: string;
  /** SHA-256 of the participant_token issued on this connection. */
  tokenHash: string;
}

/**
 * Counters for the end-of-room summary (11.3). Ids and counts only: no names, keys or chat text
 * ever reach Postgres (SECURITY.md, M11).
 */
export interface RoomStats {
  peakParticipants: number;
  queueAdds: number;
  chatMessages: number;
  hostChanges: number;
  failovers: number;
  /** Tracks that started, oldest first (capped at STATS_PLAYS_MAX). */
  plays: Array<{ videoId: string; atMs: number }>;
  /** Reaction counts per minute bucket and emoji (the rollup), capped at STATS_REACTION_BUCKETS_MAX. */
  reactions: Array<{ minuteMs: number; emoji: string; count: number }>;
}

/** Caps that keep a room record bounded however long it lives. */
export const STATS_PLAYS_MAX = 1000;
export const STATS_REACTION_BUCKETS_MAX = 2000;
/** Admitted keys kept per room (M10-46, ADR-0175): ten times the default participant cap. */
export const ADMITTED_MAX = 500;
/** Client command ids remembered per room, newest last (ADR-0239). */
export const APPLIED_COMMANDS_MAX = 256;

/**
 * A command a participant had applied under its client-chosen `cmd_id` (ADR-0239). Kept in the room
 * record, so it is saved in the same write as the change it guards: a re-sent command is applied
 * once whether or not the first write landed.
 */
export interface AppliedCommand {
  /** Participant id (the key, as the room knows it): ids from different keys never collide. */
  by: string;
  id: string;
}

/**
 * A key the room has admitted and the join token it presented (M10-46, ADR-0175). After the link
 * rotates, that key may still reconnect with that token; a new key needs the current one.
 */
export interface AdmittedKey {
  /** participantIdFor(session, verified Ed25519 key): the key, as the room knows it. */
  id: string;
  /** SHA-256 of the join token this key last joined with. */
  joinTokenHash: string;
}

/** Fresh counters. */
export function emptyStats(): RoomStats {
  return { peakParticipants: 0, queueAdds: 0, chatMessages: 0, hostChanges: 0, failovers: 0, plays: [], reactions: [] };
}

/** Everything the server knows about one room. Secrets are stored only as hashes. */
export interface RoomRecord {
  sessionId: string;
  /** The current share-link token (rotatable, separate from sessionId). */
  joinToken: string;
  name: string;
  createdAtMs: number;
  lastActivityMs: number;
  hostId: string | null;
  /** False until the creator presents the host_token in its first hello. */
  bHostClaimed: boolean;
  hostTokenHash: string;
  participants: ParticipantRecord[];
  /** First-join times by participant id, for key continuity across reconnects (capped). */
  firstJoined: Array<{ id: string; atMs: number }>;
  queue: QueueItem[];
  nowPlaying: QueueItem | null;
  playback: Playback;
  chat: ChatMessage[];
  /** Public keys kicked from this room (FR-14). */
  denylist: string[];
  /** Keys admitted so far with their join token, least recently admitted first (ADMITTED_MAX). */
  admitted: AdmittedKey[];
  /** Recent `cmd_id`s already applied (APPLIED_COMMANDS_MAX, oldest first). */
  appliedCommands: AppliedCommand[];
  nextItem: number;
  nextMessage: number;
  /** The room's broadcast counter (ADR-0066), owned by the orchestrator since ADR-0090. */
  seq: number;
  stats: RoomStats;
  /** Server time the host's connection dropped (grace running), for the failover metric. */
  hostLostAtMs: number | null;
}

/** The last host pulse (Phase 11: a key with a 2 s TTL). */
export interface PlayheadRecord {
  itemId: string;
  posMs: number;
  sampledAtServerMs: number;
  receivedMs: number;
  bPlaying: boolean;
}

/**
 * Storage for rooms. What a getter returns depends on the store, and callers must be correct for
 * both: InMemoryStateStore returns copies, while RedisStateStore's GetRoom and Peek hand out its
 * cached object (no clone per command, PERFORMANCE.md). So only the holder of the room's lock
 * mutates a GetRoom result, it saves with PutRoom or calls Invalidate when it fails half way, and
 * every reader outside the lock (Peek, lock-free REST reads) treats the result as read-only.
 * LocalCopy always returns a copy.
 */
export interface StateStore {
  /**
   * True when the backing store can lose data the orchestrator still remembers (a Redis primary
   * restarted empty or a lagging replica promoted): enables minimal reconstruction (11.4.3).
   */
  readonly bCanLoseData?: boolean;
  /** Ids of rooms whose last activity is at or before cutoffMs (the FR-10 sweeper). */
  ListIdleRoomIds?(cutoffMs: number): Promise<string[]>;
  /** True if the room was closed recently (a tombstone), so it must not be rebuilt. */
  WasClosed?(sessionId: string): Promise<boolean>;
  /** The newest copy this process holds of a room, even if the store no longer has it. */
  LocalCopy?(sessionId: string): RoomRecord | null;
  /**
   * The local copy if it was confirmed against the store within maxAgeMs, without a round trip
   * (the volatile fast path: pulses and reactions read, never write). Null if none or too old.
   */
  Peek?(sessionId: string, maxAgeMs: number): RoomRecord | null;
  /** Drops the local copy after a failed change (stores that hand out their cached object). */
  Invalidate?(sessionId: string): void;
  /** Counts a reaction in the rollup outside the room record (Redis: HINCRBY). */
  AddReaction?(sessionId: string, minuteMs: number, emoji: string): Promise<void>;
  /** The rollup AddReaction built, for the end-of-room summary. */
  ReadReactions?(sessionId: string): Promise<Array<{ minuteMs: number; emoji: string; count: number }>>;
  /** Called with room ids the store found it lost (data-loss detection), to rebuild them. */
  OnDataLoss?(handler: (sessionIds: string[]) => void): void;
  GetRoom(sessionId: string): Promise<RoomRecord | null>;
  /** Writes the room and keeps the join-token index in step. */
  PutRoom(room: RoomRecord): Promise<void>;
  DeleteRoom(sessionId: string): Promise<void>;
  FindRoomByJoinToken(joinToken: string): Promise<string | null>;
  ListRoomIds(): Promise<string[]>;
  CountRooms(): Promise<number>;
  SetPlayhead(sessionId: string, playhead: PlayheadRecord): Promise<void>;
  GetPlayhead(sessionId: string): Promise<PlayheadRecord | null>;
}
