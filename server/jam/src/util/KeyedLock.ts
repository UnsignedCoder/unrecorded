/**
 * Serialises async work per key (one room at a time), FIFO. The StateStore is async, so without
 * this two commands for the same room could read the same record and lose a write.
 */
export class KeyedLock {
  private readonly Tails = new Map<string, Promise<void>>();

  /** Runs fn after every earlier fn for the same key has settled. */
  Run<T>(key: string, fn: () => Promise<T>): Promise<T> {
    const prev = this.Tails.get(key) ?? Promise.resolve();
    const result = prev.then(fn, fn);
    const tail = result.then(
      () => undefined,
      () => undefined,
    );
    this.Tails.set(key, tail);
    void tail.then(() => {
      if (this.Tails.get(key) === tail) this.Tails.delete(key);
    });
    return result;
  }
}
