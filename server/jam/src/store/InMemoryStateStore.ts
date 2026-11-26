/**
 * The Phase 10 StateStore. Records are deep-copied in and out (structuredClone), so the
 * orchestrator behaves exactly as it will against Redis: nothing is shared by reference.
 */
import type { PlayheadRecord, RoomRecord, StateStore } from './StateStore.ts';

/** Maps keyed by random ids; no plain objects, so no prototype keys. */
export class InMemoryStateStore implements StateStore {
  private readonly Rooms = new Map<string, RoomRecord>();
  private readonly ByJoinToken = new Map<string, string>();
  private readonly Playheads = new Map<string, PlayheadRecord>();

  async GetRoom(sessionId: string): Promise<RoomRecord | null> {
    const r = this.Rooms.get(sessionId);
    return r ? structuredClone(r) : null;
  }

  async PutRoom(room: RoomRecord): Promise<void> {
    const old = this.Rooms.get(room.sessionId);
    if (old && old.joinToken !== room.joinToken) this.ByJoinToken.delete(old.joinToken);
    this.ByJoinToken.set(room.joinToken, room.sessionId);
    this.Rooms.set(room.sessionId, structuredClone(room));
  }

  async DeleteRoom(sessionId: string): Promise<void> {
    const old = this.Rooms.get(sessionId);
    if (old) this.ByJoinToken.delete(old.joinToken);
    this.Rooms.delete(sessionId);
    this.Playheads.delete(sessionId);
  }

  async FindRoomByJoinToken(joinToken: string): Promise<string | null> {
    return this.ByJoinToken.get(joinToken) ?? null;
  }

  async ListRoomIds(): Promise<string[]> {
    return [...this.Rooms.keys()];
  }

  async CountRooms(): Promise<number> {
    return this.Rooms.size;
  }

  async SetPlayhead(sessionId: string, playhead: PlayheadRecord): Promise<void> {
    if (this.Rooms.has(sessionId)) this.Playheads.set(sessionId, { ...playhead });
  }

  async GetPlayhead(sessionId: string): Promise<PlayheadRecord | null> {
    const p = this.Playheads.get(sessionId);
    return p ? { ...p } : null;
  }
}
