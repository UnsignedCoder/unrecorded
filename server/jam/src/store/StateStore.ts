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
  nextItem: number;
  nextMessage: number;
}

/** The last host pulse (Phase 11: a key with a 2 s TTL). */
export interface PlayheadRecord {
  itemId: string;
  posMs: number;
  sampledAtServerMs: number;
  receivedMs: number;
  bPlaying: boolean;
}

/** Storage for rooms. Implementations return copies: mutating a result never changes the store. */
export interface StateStore {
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
