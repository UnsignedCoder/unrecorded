/**
 * The local write-ahead buffer (11.4.1). When a Redis write fails fast (down or timed out), the
 * entry waits here and is replayed in order once the connection is back. Bounded twice: by count
 * (the oldest entry is dropped) and by age (entries older than maxAgeMs are dropped at replay),
 * because a Jam message minutes late is worse than none: clients recover through seq-gap resync.
 *
 * Coalescing (optional, by key) keeps only the newest entry per key at the position of the newest
 * write, which is right for whole-record writes (the room store): the final state is the same and
 * the buffer can't fill up with one busy room.
 */
import type { JamMetrics } from '../metrics/Metrics.ts';
import { log } from '../util/log.ts';

/** One buffered write. */
interface Entry<T> {
  key: string;
  value: T;
  atMs: number;
}

/** Limits and behaviour of one buffer. */
export interface BufferOptions {
  name: string;
  maxEntries: number;
  maxAgeMs: number;
  /** Keep only the newest entry per key. */
  bCoalesce: boolean;
}

/** FIFO of writes waiting for Redis. */
export class WriteAheadBuffer<T> {
  private readonly Options: BufferOptions;
  private readonly Apply: (key: string, value: T) => Promise<void>;
  private readonly Metrics: JamMetrics | null;
  private Entries: Array<Entry<T>> = [];
  private Replaying: Promise<boolean> | null = null;

  constructor(options: BufferOptions, apply: (key: string, value: T) => Promise<void>, metrics: JamMetrics | null = null) {
    this.Options = options;
    this.Apply = apply;
    this.Metrics = metrics;
  }

  /** Entries waiting. */
  get Size(): number {
    return this.Entries.length;
  }

  /** True if a write for key is waiting. */
  Has(key: string): boolean {
    return this.Entries.some((e) => e.key === key);
  }

  /** The newest write waiting for key, or undefined. */
  Newest(key: string): T | undefined {
    for (let i = this.Entries.length - 1; i >= 0; i--) if (this.Entries[i]!.key === key) return this.Entries[i]!.value;
    return undefined;
  }

  /** Appends a write (or replaces the older write for the same key when coalescing). */
  Push(key: string, value: T): void {
    if (this.Options.bCoalesce) this.Entries = this.Entries.filter((e) => e.key !== key);
    this.Entries.push({ key, value, atMs: performance.now() });
    while (this.Entries.length > this.Options.maxEntries) {
      this.Entries.shift();
      this.Metrics?.BufferDropped.inc({ buffer: this.Options.name });
    }
    this.Metrics?.BufferDepth.set({ buffer: this.Options.name }, this.Entries.length);
  }

  /**
   * Replays in order, one at a time; stops at the first failure and keeps the rest. Resolves true
   * when the buffer is empty. Concurrent calls share one replay.
   */
  Replay(): Promise<boolean> {
    if (!this.Replaying) {
      this.Replaying = this.Run().finally(() => {
        this.Replaying = null;
      });
    }
    return this.Replaying;
  }

  private async Run(): Promise<boolean> {
    let replayed = 0;
    let dropped = 0;
    while (this.Entries.length > 0) {
      const e = this.Entries[0]!;
      if (performance.now() - e.atMs > this.Options.maxAgeMs) {
        this.Entries.shift();
        dropped++;
        this.Metrics?.BufferDropped.inc({ buffer: this.Options.name });
        continue;
      }
      try {
        await this.Apply(e.key, e.value);
      } catch {
        break;
      }
      // A newer write for the same key may have replaced this entry while we awaited.
      if (this.Entries[0] === e) this.Entries.shift();
      replayed++;
      this.Metrics?.BufferReplayed.inc({ buffer: this.Options.name });
    }
    this.Metrics?.BufferDepth.set({ buffer: this.Options.name }, this.Entries.length);
    if (replayed || dropped) log('info', 'wab.replayed', { buffer: this.Options.name, replayed, dropped, left: this.Entries.length });
    return this.Entries.length === 0;
  }
}
