/**
 * Room timers the orchestrator owns (the FR-09 failover grace). Single process: setTimeout.
 * Split deployment: a Redis sorted set any orchestrator can claim from (cluster/Coordination.ts),
 * so a grace period started by an orchestrator that dies still fires (ADR-0091).
 *
 * Delivery is at least once (ADR-0239): a handler that fails (its promise rejects) gets the timer
 * again later, so handlers must check the room's state before acting, as OnTimer does.
 */

/** A timer that came due. */
export interface DueTimer {
  kind: string;
  sessionId: string;
}

/**
 * Handles a due timer. A rejected promise means "not done": the timer is delivered again.
 * A void return or a resolved promise means done.
 */
export type DueHandler = (t: DueTimer) => Promise<void> | void;

/** Schedules and cancels per-room timers; at most one timer per (kind, room). */
export interface TimerService {
  /** Starts delivering due timers to onDue. */
  Start(onDue: DueHandler): void;
  Stop(): void;
  /** (Re)schedules the (kind, room) timer to fire after delayMs. */
  Schedule(kind: string, sessionId: string, delayMs: number): void;
  Cancel(kind: string, sessionId: string): void;
}

/** In-process timers (Phase 10 behaviour). */
export class LocalTimers implements TimerService {
  private readonly Timers = new Map<string, NodeJS.Timeout>();
  /** The live generation per key, set by Schedule and dropped by Cancel: a retry of any other generation is dropped. */
  private readonly Generations = new Map<string, number>();
  private LastGeneration = 0;
  private OnDue: DueHandler | null = null;
  private readonly RetryMs: number;
  private readonly MaxAttempts: number;

  /**
   * @param retryMs delay before a failed handler gets the timer again
   * @param maxAttempts deliveries per Schedule; in one process a store that fails this often is
   *        down, and the room's next locked access catches an overdue failover up (Orchestrator.InRoom)
   */
  constructor(retryMs = 1000, maxAttempts = 5) {
    this.RetryMs = retryMs;
    this.MaxAttempts = maxAttempts;
  }

  Start(onDue: DueHandler): void {
    this.OnDue = onDue;
  }

  Stop(): void {
    for (const t of this.Timers.values()) clearTimeout(t);
    this.Timers.clear();
    this.Generations.clear();
    this.OnDue = null;
  }

  Schedule(kind: string, sessionId: string, delayMs: number): void {
    this.Arm(`${kind}|${sessionId}`, kind, sessionId, delayMs, 1, this.Bump(`${kind}|${sessionId}`));
  }

  Cancel(kind: string, sessionId: string): void {
    const key = `${kind}|${sessionId}`;
    this.Clear(key);
    this.Generations.delete(key);
  }

  /**
   * A generation never used before, by any key: Cancel and a finished timer drop their entry, so
   * a per-key count would restart at 1 and let a stale in-flight retry pass for the new timer.
   */
  private Bump(key: string): number {
    const gen = ++this.LastGeneration;
    this.Generations.set(key, gen);
    return gen;
  }

  private Clear(key: string): void {
    const t = this.Timers.get(key);
    if (t) clearTimeout(t);
    this.Timers.delete(key);
  }

  private Arm(key: string, kind: string, sessionId: string, delayMs: number, attempt: number, gen: number): void {
    this.Clear(key);
    const t = setTimeout(() => {
      this.Timers.delete(key);
      const onDue = this.OnDue;
      if (!onDue) return;
      Promise.resolve()
        .then(() => onDue({ kind, sessionId }))
        .then(
          () => {
            if (this.Generations.get(key) === gen) this.Generations.delete(key);
          },
          () => {
            // A newer Schedule or a Cancel since this one wins; otherwise try again while attempts last.
            if (this.OnDue && this.Generations.get(key) === gen && attempt < this.MaxAttempts) this.Arm(key, kind, sessionId, this.RetryMs, attempt + 1, gen);
          },
        );
    }, delayMs);
    t.unref();
    this.Timers.set(key, t);
  }
}
