/**
 * End-of-room summaries (11.3): what the persistence worker writes to Postgres when a room closes.
 * Ids, counts and public video ids only; never names, keys, tokens or chat text.
 */
import type { RoomRecord } from '../store/StateStore.ts';

/** One closed room. */
export interface RoomSummary {
  /** Format version of this record. */
  v: 1;
  sessionId: string;
  createdAtMs: number;
  closedAtMs: number;
  closeReason: 'expired' | 'shutdown';
  peakParticipants: number;
  distinctParticipants: number;
  queueAdds: number;
  chatMessages: number;
  hostChanges: number;
  failovers: number;
  plays: Array<{ videoId: string; atMs: number }>;
  reactions: Array<{ minuteMs: number; emoji: string; count: number }>;
}

/** Builds the summary of a room that is closing. */
export function summarise(room: RoomRecord, closedAtMs: number, reason: RoomSummary['closeReason']): RoomSummary {
  return {
    v: 1,
    sessionId: room.sessionId,
    createdAtMs: room.createdAtMs,
    closedAtMs,
    closeReason: reason,
    peakParticipants: room.stats.peakParticipants,
    distinctParticipants: room.firstJoined.length,
    queueAdds: room.stats.queueAdds,
    chatMessages: room.stats.chatMessages,
    hostChanges: room.stats.hostChanges,
    failovers: room.stats.failovers,
    plays: room.stats.plays.map((p) => ({ ...p })),
    reactions: room.stats.reactions.map((r) => ({ ...r })),
  };
}

/** Where the orchestrator hands summaries (a Redis stream in the split deployment). */
export interface SummarySink {
  Emit(summary: RoomSummary): Promise<void>;
}

/** Keeps summaries in memory (single process and tests). Bounded. */
export class MemorySummarySink implements SummarySink {
  readonly Items: RoomSummary[] = [];

  async Emit(summary: RoomSummary): Promise<void> {
    this.Items.push(summary);
    if (this.Items.length > 1000) this.Items.shift();
  }
}
