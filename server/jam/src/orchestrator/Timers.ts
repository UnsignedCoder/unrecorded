/**
 * Room timers the orchestrator owns (the FR-09 failover grace). Single process: setTimeout.
 * Split deployment: a Redis sorted set any orchestrator can claim from (cluster/RedisTimers.ts),
 * so a grace period started by an orchestrator that dies still fires (ADR-0091).
 */

/** A timer that came due. */
export interface DueTimer {
  kind: string;
  sessionId: string;
}

/** Schedules and cancels per-room timers; at most one timer per (kind, room). */
export interface TimerService {
  /** Starts delivering due timers to onDue. */
  Start(onDue: (t: DueTimer) => void): void;
  Stop(): void;
  /** (Re)schedules the (kind, room) timer to fire after delayMs. */
  Schedule(kind: string, sessionId: string, delayMs: number): void;
  Cancel(kind: string, sessionId: string): void;
}

/** In-process timers (Phase 10 behaviour). */
export class LocalTimers implements TimerService {
  private readonly Timers = new Map<string, NodeJS.Timeout>();
  private OnDue: ((t: DueTimer) => void) | null = null;

  Start(onDue: (t: DueTimer) => void): void {
    this.OnDue = onDue;
  }

  Stop(): void {
    for (const t of this.Timers.values()) clearTimeout(t);
    this.Timers.clear();
    this.OnDue = null;
  }

  Schedule(kind: string, sessionId: string, delayMs: number): void {
    this.Cancel(kind, sessionId);
    const key = `${kind}|${sessionId}`;
    const t = setTimeout(() => {
      this.Timers.delete(key);
      this.OnDue?.({ kind, sessionId });
    }, delayMs);
    t.unref();
    this.Timers.set(key, t);
  }

  Cancel(kind: string, sessionId: string): void {
    const key = `${kind}|${sessionId}`;
    const t = this.Timers.get(key);
    if (t) clearTimeout(t);
    this.Timers.delete(key);
  }
}
