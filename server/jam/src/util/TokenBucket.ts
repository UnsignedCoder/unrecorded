/**
 * Token bucket rate limiter (doc §13): `burst` tokens, refilled at `perSecond`.
 */
import { monoNow } from '../clock.ts';

/** One bucket. Not shared between participants or rooms. */
export class TokenBucket {
  /** Current tokens (fractional). */
  private Tokens: number;
  /** Last refill, monotonic ms. */
  private Last: number;
  private readonly Burst: number;
  private readonly PerSecond: number;
  private readonly Now: () => number;

  constructor(burst: number, perSecond: number, now: () => number = monoNow) {
    this.Burst = burst;
    this.PerSecond = perSecond;
    this.Now = now;
    this.Tokens = burst;
    this.Last = now();
  }

  /** Takes one token. Returns 0 on success, else the ms until a token is available. */
  Take(): number {
    return this.TakeN(1);
  }

  /**
   * Takes `cost` tokens at once (a byte budget), or none. Returns 0 on success, else the ms until
   * that many are available; a cost above the burst can never pass.
   */
  TakeN(cost: number): number {
    const t = this.Now();
    this.Tokens = Math.min(this.Burst, this.Tokens + ((t - this.Last) / 1000) * this.PerSecond);
    this.Last = t;
    if (this.Tokens >= cost) {
      this.Tokens -= cost;
      return 0;
    }
    if (this.PerSecond <= 0 || cost > this.Burst) return Number.MAX_SAFE_INTEGER;
    return Math.max(1, Math.ceil(((cost - this.Tokens) / this.PerSecond) * 1000));
  }
}

/** A bounded map of buckets keyed by a string (IP, participant). Evicts the oldest past `max`. */
export class BucketMap {
  private readonly Buckets = new Map<string, TokenBucket>();
  private readonly Burst: number;
  private readonly PerSecond: number;
  private readonly Max: number;

  constructor(spec: [number, number], max = 10000) {
    this.Burst = spec[0];
    this.PerSecond = spec[1];
    this.Max = max;
  }

  /** Takes one token from the key's bucket; 0 on success, else retry-after ms. */
  Take(key: string): number {
    let b = this.Buckets.get(key);
    if (!b) {
      if (this.Buckets.size >= this.Max) {
        const oldest = this.Buckets.keys().next().value;
        if (oldest !== undefined) this.Buckets.delete(oldest);
      }
      b = new TokenBucket(this.Burst, this.PerSecond);
      this.Buckets.set(key, b);
    }
    return b.Take();
  }

  /** Forgets a key (participant left). */
  Delete(key: string): void {
    this.Buckets.delete(key);
  }
}
