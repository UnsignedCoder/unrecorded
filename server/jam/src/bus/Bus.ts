/**
 * The only channel between gateway/ and orchestrator/ (JAM_SERVER.md). Phase 10 runs the
 * in-process implementation; Phase 11 swaps in Redis Pub/Sub with the same messages.
 *
 * Contract every implementation keeps: messages on one topic are delivered in publish order,
 * asynchronously (never re-entrantly inside Publish).
 */
import type { ClientMessage, ServerEventMap, ServerEventType } from '../../../../protocol/jam/generated/jam-types.ts';

/** Topic the orchestrator listens on. */
export const TOPIC_ORCHESTRATOR = 'jam.orchestrator';
/** Topic the gateway listens on (the Redis Bus maps it to one channel per room). */
export const TOPIC_GATEWAY = 'jam.gateway';

/**
 * Broadcasts that are ephemeral (not room state) and so don't advance the room seq: missing one
 * never needs a resync, and the sender can be left out without opening a seq gap for it.
 */
export const VOLATILE_EVENTS: ReadonlySet<string> = new Set(['playhead', 'reaction_burst']);

/** A hello whose signature the gateway has verified. Fields are as sent, not yet cleaned. */
export interface VerifiedHello {
  joinToken: string;
  publicKey: string;
  displayName: string;
  avatarUrl?: string;
  channelId?: string;
  hostToken?: string;
}

/** One attached participant as a gateway knows it (roll call after a lost shard, 11.4.3). */
export interface RollCallMember {
  connId: string;
  participantId: string;
  hello: VerifiedHello;
  /** SHA-256 of the join token the hello presented, so a rebuilt room still admits it (M10-46). */
  joinTokenHash?: string;
  /** Gateway monotonic-anchored server time when the connection attached. */
  attachedAtMs: number;
}

/** Gateway → orchestrator. `replyTo` addresses one orchestrator instead of the room's owner. */
export type ToOrchestrator =
  | { kind: 'join'; connId: string; sessionId: string; hello: VerifiedHello; reSeq: number }
  | { kind: 'command'; connId: string; sessionId: string; participantId: string; message: ClientMessage; receivedAtMs?: number }
  | { kind: 'disconnect'; connId: string; sessionId: string; participantId: string }
  | { kind: 'rollcall_reply'; sessionId: string; requestId: string; replyTo: string; gatewayId: string; seq: number; members: RollCallMember[] };

/** A server event with its payload type tied to its name. */
export type OutEvent = { [K in ServerEventType]: { type: K; payload: ServerEventMap[K] } }[ServerEventType];

/**
 * Orchestrator → gateway. Every message names its room, so a Bus can route it on the room's
 * channel (11.2.5). `seq` is the room's broadcast counter, stamped by the orchestrator under the
 * room lock (ADR-0090): state broadcasts carry the advanced value, volatile and private messages
 * the current one. `sentAtMs` is server time at publish, for the fan-out latency metric.
 */
export type ToGateway =
  | { kind: 'attach'; connId: string; sessionId: string; participantId: string }
  | { kind: 'broadcast'; sessionId: string; seq: number; event: OutEvent; exceptConnId?: string; sentAtMs?: number }
  | { kind: 'private'; sessionId: string; connId: string; seq?: number; event: OutEvent }
  | { kind: 'close'; sessionId: string; connId: string; code: number; reason: string }
  | { kind: 'close_room'; sessionId: string; code: number; reason: string }
  | { kind: 'rollcall'; sessionId: string; requestId: string; replyTo: string };

/** Topic → message type. */
export interface BusTopics {
  [TOPIC_ORCHESTRATOR]: ToOrchestrator;
  [TOPIC_GATEWAY]: ToGateway;
}

/** Publish/subscribe between the two halves. */
export interface Bus {
  /** Queues a message; delivery is asynchronous and ordered per topic. */
  Publish<T extends keyof BusTopics>(topic: T, message: BusTopics[T]): void;
  /** Registers a handler; returns an unsubscribe function. */
  Subscribe<T extends keyof BusTopics>(topic: T, handler: (message: BusTopics[T]) => void | Promise<void>): () => void;
  /** Resolves when everything published so far has been handed to handlers. */
  Drain(): Promise<void>;
  /**
   * Gateway side: start receiving the room's messages. Resolves once the subscription is live, so
   * a join published after it can't race its own answers. Optional: the in-process Bus delivers
   * everything everywhere.
   */
  WatchRoom?(sessionId: string): Promise<void>;
  /** Gateway side: stop receiving the room's messages (last local connection gone). */
  UnwatchRoom?(sessionId: string): void;
}
