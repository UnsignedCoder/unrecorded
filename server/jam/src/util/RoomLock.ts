/**
 * Mutual exclusion per room. Single process: KeyedLock (FIFO in memory). Split deployment: the
 * Redis lease in cluster/RedisRoomLock.ts on top of a KeyedLock, so two orchestrators never
 * mutate one room at the same time (ADR-0091).
 */
export interface RoomLock {
  /** Runs fn after every earlier fn for the same key has settled, holding the room exclusively. */
  Run<T>(key: string, fn: () => Promise<T>): Promise<T>;
}
