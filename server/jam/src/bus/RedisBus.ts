/**
 * The Phase 11 Bus over Redis Pub/Sub (11.1, 11.2.5). Channels:
 *
 * - `jam:room:{id}`: everything the orchestrator sends about one room (broadcasts, privates,
 *   attach, close, roll calls). Every gateway with a socket in the room subscribes, so a room may
 *   span gateways (during a drain or after a gateway dies) and still see one ordered stream.
 * - `jam:orch:{instance}`: commands for the rooms an orchestrator owns (rendezvous hashing over
 *   the live orchestrators, cluster/Membership.ts), and roll-call replies addressed to it.
 *
 * Ordering: each process publishes on one connection and receives on one, and Redis handles a
 * connection's commands in order, so messages from one publisher arrive in publish order across
 * all channels (the Bus contract, ADR-0066). Handlers run synchronously in arrival order.
 *
 * Resilience: while Redis is down, publishes wait in a bounded, ordered write-ahead buffer and are
 * replayed on reconnect (11.4.1). A command PUBLISH that nobody received (the owner just died)
 * is re-routed once to the new owner.
 */
import type { Bus, BusTopics, ToGateway, ToOrchestrator } from './Bus.ts';
import { TOPIC_GATEWAY, TOPIC_ORCHESTRATOR } from './Bus.ts';
import type { RedisConnection } from '../redis/RedisClient.ts';
import { WriteAheadBuffer } from '../redis/WriteAheadBuffer.ts';
import type { LiveMembers } from '../cluster/Membership.ts';
import type { JamMetrics } from '../metrics/Metrics.ts';
import { log } from '../util/log.ts';

/** Channel names. */
export const channels = {
  room: (id: string): string => `jam:room:{${id}}`,
  orchestrator: (instance: string): string => `jam:orch:${instance}`,
  gatewayRooms: (instance: string): string => `jam:gw:${instance}:rooms`,
};

type AnyHandler = (message: never) => void | Promise<void>;

interface Outgoing {
  topic: string;
  channel: string | null;
  sessionId: string;
  payload: string;
  bRetried: boolean;
}

/** Redis Pub/Sub implementation of Bus. */
export class RedisBus implements Bus {
  private readonly Pub: RedisConnection;
  private readonly Sub: RedisConnection;
  private readonly InstanceId: string;
  private readonly Orchestrators: LiveMembers | null;
  private readonly Metrics: JamMetrics | null;
  private readonly Handlers = new Map<string, AnyHandler[]>();
  private readonly Buffer: WriteAheadBuffer<Outgoing>;
  private InFlight = 0;
  private Idle: Array<() => void> = [];

  /**
   * pub/sub: two connections. orchestrators: the live set gateways route commands with (null in an
   * orchestrator process, which only publishes to rooms and to roll-call requesters).
   */
  constructor(pub: RedisConnection, sub: RedisConnection, instanceId: string, orchestrators: LiveMembers | null, metrics: JamMetrics | null = null) {
    this.Pub = pub;
    this.Sub = sub;
    this.InstanceId = instanceId;
    this.Orchestrators = orchestrators;
    this.Metrics = metrics;
    this.Buffer = new WriteAheadBuffer<Outgoing>({ name: 'bus', maxEntries: 50000, maxAgeMs: 15000, bCoalesce: false }, (_k, o) => this.SendNow(o), metrics);
    sub.on('message', (channel: string, payload: string) => this.OnMessage(channel, payload));
    pub.on('ready', () => void this.Buffer.Replay());
  }

  Publish<T extends keyof BusTopics>(topic: T, message: BusTopics[T]): void {
    const m = message as ToGateway | ToOrchestrator;
    const o: Outgoing = { topic, channel: null, sessionId: m.sessionId, payload: JSON.stringify(m), bRetried: false };
    if (topic === TOPIC_GATEWAY) o.channel = channels.room(m.sessionId);
    else if (m.kind === 'rollcall_reply') o.channel = channels.orchestrator(m.replyTo);
    this.Metrics?.BusPublished.inc({ topic });
    if (this.Buffer.Size > 0 || !this.Pub.Ready) {
      this.Buffer.Push(m.sessionId, o);
      return;
    }
    this.InFlight++;
    this.SendNow(o)
      .catch(() => this.Buffer.Push(m.sessionId, o))
      .finally(() => this.Settle());
  }

  private Settle(): void {
    if (--this.InFlight === 0) for (const r of this.Idle.splice(0)) r();
  }

  /** PUBLISH one message; a command nobody received is re-routed once. */
  private async SendNow(o: Outgoing): Promise<void> {
    let channel = o.channel;
    let owner: string | null = null;
    if (channel === null) {
      owner = this.Orchestrators?.OwnerOf(o.sessionId) ?? null;
      // Nobody alive (a restart, or the member set itself was lost): wait up to 2 s for one.
      for (let i = 0; owner === null && i < 10; i++) {
        await new Promise((r) => setTimeout(r, 200));
        await this.Orchestrators?.Refresh().catch(() => undefined);
        owner = this.Orchestrators?.OwnerOf(o.sessionId) ?? null;
      }
      if (owner === null) {
        this.Metrics?.BusUndelivered.inc({ topic: o.topic });
        log('warn', 'bus.no_orchestrator', {});
        return;
      }
      channel = channels.orchestrator(owner);
    }
    const receivers = await this.Pub.Command(['PUBLISH', channel, o.payload]);
    if (receivers !== 0) return;
    if (o.topic === TOPIC_ORCHESTRATOR && owner !== null && !o.bRetried && this.Orchestrators) {
      this.Orchestrators.MarkDead(owner);
      await this.SendNow({ ...o, bRetried: true });
      return;
    }
    // A room message with no gateway listening is normal (everyone left); a command is not.
    if (o.topic === TOPIC_ORCHESTRATOR) this.Metrics?.BusUndelivered.inc({ topic: o.topic });
  }

  Subscribe<T extends keyof BusTopics>(topic: T, handler: (message: BusTopics[T]) => void | Promise<void>): () => void {
    const list = this.Handlers.get(topic) ?? [];
    list.push(handler as AnyHandler);
    this.Handlers.set(topic, list);
    if (topic === TOPIC_ORCHESTRATOR) {
      this.Sub.Subscribe(channels.orchestrator(this.InstanceId)).catch((e: unknown) => log('warn', 'bus.subscribe_failed', { err: String(e).slice(0, 80) }));
    }
    return () => {
      const l = this.Handlers.get(topic);
      if (l) this.Handlers.set(topic, l.filter((h) => h !== handler));
    };
  }

  async WatchRoom(sessionId: string): Promise<void> {
    await this.Sub.Subscribe(channels.room(sessionId));
    // Lets orchestrators find this gateway's rooms if it dies (cluster/Reaper.ts).
    this.Pub.Command(['SADD', channels.gatewayRooms(this.InstanceId), sessionId]).catch(() => undefined);
  }

  UnwatchRoom(sessionId: string): void {
    this.Sub.Unsubscribe(channels.room(sessionId));
    this.Pub.Command(['SREM', channels.gatewayRooms(this.InstanceId), sessionId]).catch(() => undefined);
  }

  Drain(): Promise<void> {
    if (this.InFlight === 0) return Promise.resolve();
    return new Promise((r) => this.Idle.push(r));
  }

  /** Messages waiting for Redis (tests, metrics). */
  Buffered(): number {
    return this.Buffer.Size;
  }

  private OnMessage(channel: string, payload: string): void {
    const topic = channel.startsWith('jam:orch:') ? TOPIC_ORCHESTRATOR : channel.startsWith('jam:room:') ? TOPIC_GATEWAY : null;
    if (!topic) return;
    let m: unknown;
    try {
      m = JSON.parse(payload);
    } catch {
      log('warn', 'bus.bad_message', { channel: channel.slice(0, 40) });
      return;
    }
    for (const h of this.Handlers.get(topic) ?? []) {
      try {
        const r = (h as (x: unknown) => void | Promise<void>)(m);
        if (r instanceof Promise) r.catch((e: unknown) => log('error', 'bus.handler_failed', { topic, err: String(e) }));
      } catch (e) {
        log('error', 'bus.handler_failed', { topic, err: String(e) });
      }
    }
  }
}
