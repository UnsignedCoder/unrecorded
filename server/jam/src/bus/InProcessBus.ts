/**
 * In-process Bus: one FIFO queue drained in a microtask. Handlers run in publish order and never
 * inside Publish, the same ordering guarantee Redis Pub/Sub gives per channel.
 */
import type { Bus, BusTopics } from './Bus.ts';
import { log } from '../util/log.ts';

type AnyHandler = (message: never) => void | Promise<void>;

/** The Phase 10 Bus. */
export class InProcessBus implements Bus {
  private readonly Handlers = new Map<string, AnyHandler[]>();
  private readonly Queue: Array<{ topic: string; message: unknown }> = [];
  private bScheduled = false;
  private Idle: Promise<void> = Promise.resolve();
  private ResolveIdle: (() => void) | null = null;

  Publish<T extends keyof BusTopics>(topic: T, message: BusTopics[T]): void {
    this.Queue.push({ topic, message });
    if (this.bScheduled) return;
    this.bScheduled = true;
    this.Idle = new Promise((r) => (this.ResolveIdle = r));
    queueMicrotask(() => this.Run());
  }

  Subscribe<T extends keyof BusTopics>(topic: T, handler: (message: BusTopics[T]) => void | Promise<void>): () => void {
    const list = this.Handlers.get(topic) ?? [];
    list.push(handler as AnyHandler);
    this.Handlers.set(topic, list);
    return () => {
      const l = this.Handlers.get(topic);
      if (l) this.Handlers.set(topic, l.filter((h) => h !== handler));
    };
  }

  Drain(): Promise<void> {
    return this.Idle;
  }

  private Run(): void {
    while (this.Queue.length > 0) {
      const { topic, message } = this.Queue.shift()!;
      for (const h of this.Handlers.get(topic) ?? []) {
        try {
          const r = (h as (m: unknown) => void | Promise<void>)(message);
          if (r instanceof Promise) r.catch((e: unknown) => log('error', 'bus.handler_failed', { topic, err: String(e) }));
        } catch (e) {
          log('error', 'bus.handler_failed', { topic, err: String(e) });
        }
      }
    }
    this.bScheduled = false;
    this.ResolveIdle?.();
  }
}
