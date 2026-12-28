/**
 * The orchestrator: the single authority over room state (JAM_SERVER.md). It validates who may do
 * what, applies queue and playback rules, owns the failover and expiry timers, and publishes
 * events to the gateway over the Bus. It never touches a socket.
 *
 * Every room mutation runs under that room's lock and is write-then-broadcast: events produced
 * while handling a command go to an outbox and are published only after the record is saved to
 * the StateStore (11.2.6). The orchestrator also stamps each event with the room's seq (ADR-0090),
 * so a room split across gateways still sees one gap-free counter.
 *
 * Phase 11 keeps it stateless: room state lives in the StateStore, the lock and the timers are
 * pluggable (Redis lease and sorted set in the split deployment), and what stays in memory
 * (reaction windows, token buckets) is per-room soft state that is safe to lose (ADR-0091).
 */
import type { Bus, OutEvent, RollCallMember, ToGateway, ToOrchestrator, VerifiedHello } from '../bus/Bus.ts';
import { TOPIC_GATEWAY, TOPIC_ORCHESTRATOR, VOLATILE_EVENTS } from '../bus/Bus.ts';
import type { ParticipantRecord, RoomRecord, StateStore } from '../store/StateStore.ts';
import { APPLIED_COMMANDS_MAX, emptyStats, STATS_PLAYS_MAX, STATS_REACTION_BUCKETS_MAX } from '../store/StateStore.ts';
import type { JamConfig } from '../config.ts';
import type {
  ClientMessage, ErrorCode, Limits, Playback, QueueItem, RoomState, Track, ReactionEmoji,
  CreateRoomResponse, ResolveJoinResponse, AddToQueueResponse, SkipResponse, TransferHostResponse, MetaResponse,
  DriftReportRequest, DriftReportResponse,
} from '../../../../protocol/jam/generated/jam-types.ts';
import { serverNow } from '../clock.ts';
import { BucketMap } from '../util/TokenBucket.ts';
import { KeyedLock } from '../util/KeyedLock.ts';
import type { RoomLock } from '../util/RoomLock.ts';
import { LocalTimers, type DueTimer, type TimerService } from './Timers.ts';
import type { SummarySink } from '../persist/Summary.ts';
import { summarise } from '../persist/Summary.ts';
import type { JamMetrics } from '../metrics/Metrics.ts';
import type { Flags } from '../flags/Flags.ts';
import { hashEquals, hashSecret, participantIdFor, randomId, randomSecret } from '../util/crypto.ts';
import { allowChannelId, allowImageUrl, cleanText } from './identity.ts';
import { admitsJoinToken, forgetAdmitted, rememberAdmitted } from './admission.ts';
import { log } from '../util/log.ts';
import { PROTOCOL_VERSION } from '../protocol/Protocol.ts';

/** Close codes the orchestrator asks the gateway to use. */
export const CLOSE_NORMAL = 1000;
export const CLOSE_HANDSHAKE_FAILED = 4001;
export const CLOSE_KICKED = 4003;
export const CLOSE_ROOM_CLOSED = 4004;
export const CLOSE_REPLACED = 4005;

/** The fixed reaction set (must match common.schema.json ReactionEmoji). */
export const REACTIONS: ReactionEmoji[] = ['🔥', '❤️', '😂', '👏', '🎉', '😮', '😢', '🙌', '💃', '🤘', '👍', '🎶'];

/**
 * How far a rebuilt room's seq jumps ahead (11.4.3). Any client that saw the old counter sees a
 * gap on the next message (a playhead pulse at the latest) and resyncs to the rebuilt state.
 */
export const RESYNC_SEQ_JUMP = 1000;

const DJ_MESSAGE = "You're the DJ now";
const GRACE = 'grace';
/** How far past the grace an overdue failover is caught up on the room's next access (ADR-0239). */
const GRACE_CATCH_UP_SLACK_MS = 2000;
/** A failed operation, mapped to an error event (WS) or an HTTP status (REST). */
export interface Failure {
  ok: false;
  code: ErrorCode;
  message: string;
  retryAfterMs?: number;
  /** HTTP status when it differs from the code's usual one (503 for capacity and flags). */
  status?: number;
}

/** Success with a value. */
export interface Success<T> {
  ok: true;
  value: T;
}

/** Result of an orchestrator operation. */
export type Outcome<T> = Success<T> | Failure;

function fail(code: ErrorCode, message: string, retryAfterMs?: number, status?: number): Failure {
  const f: Failure = { ok: false, code, message };
  if (retryAfterMs !== undefined) f.retryAfterMs = retryAfterMs;
  if (status !== undefined) f.status = status;
  return f;
}

function ok<T>(value: T): Success<T> {
  return { ok: true, value };
}

/** Who is acting: a participant, and the connection it acted on (null for REST). */
interface Actor {
  participantId: string;
  connId: string | null;
}

/** Reactions collected during one window. */
interface ReactionWindow {
  timer: NodeJS.Timeout;
  counts: Map<string, { count: number; from: Set<string> }>;
}

/** Roll-call replies being collected for one rebuild. */
interface RollCall {
  members: Map<string, RollCallMember>;
  maxSeq: number;
}

/** Optional collaborators; the defaults are the Phase 10 single-process ones. */
export interface OrchestratorDeps {
  lock?: RoomLock;
  timers?: TimerService;
  summaries?: SummarySink;
  metrics?: JamMetrics;
  flags?: Flags;
  /** This instance's id; roll-call replies are addressed to it. */
  instanceId?: string;
  /** How long a rebuild waits for gateways to answer the roll call. */
  rollCallWaitMs?: number;
}

/** The authority half of the server. */
export class Orchestrator {
  readonly InstanceId: string;
  private readonly Config: JamConfig;
  private readonly BusRef: Bus;
  private readonly Store: StateStore;
  private readonly Locks: RoomLock;
  private readonly Timers: TimerService;
  private readonly Summaries: SummarySink | null;
  private readonly Metrics: JamMetrics | null;
  private readonly FlagsRef: Flags | null;
  private readonly RollCallWaitMs: number;
  private readonly Reactions = new Map<string, ReactionWindow>();
  private readonly ReactionBuckets: BucketMap;
  private readonly ChatBuckets: BucketMap;
  private readonly QueueBuckets: BucketMap;
  private readonly PlayheadBuckets: BucketMap;
  private readonly DriftBuckets: BucketMap;
  /** Events produced while a room is being handled, published after its write. */
  private readonly Outboxes = new WeakMap<RoomRecord, ToGateway[]>();
  private readonly RollCalls = new Map<string, RollCall>();
  /** Last seq this instance published per room (the volatile fast path's seq). */
  private readonly PublishedSeq = new Map<string, number>();
  private Sweeper: NodeJS.Timeout | null = null;
  private Gauges: NodeJS.Timeout | null = null;
  private Unsubscribe: (() => void) | null = null;

  constructor(config: JamConfig, bus: Bus, store: StateStore, deps: OrchestratorDeps = {}) {
    this.Config = config;
    this.BusRef = bus;
    this.Store = store;
    this.Locks = deps.lock ?? new KeyedLock();
    this.Timers = deps.timers ?? new LocalTimers();
    this.Summaries = deps.summaries ?? null;
    this.Metrics = deps.metrics ?? null;
    this.FlagsRef = deps.flags ?? null;
    this.InstanceId = deps.instanceId ?? 'orch-local';
    this.RollCallWaitMs = deps.rollCallWaitMs ?? 400;
    this.ReactionBuckets = new BucketMap(config.reactionBucket);
    this.ChatBuckets = new BucketMap(config.chatBucket);
    this.QueueBuckets = new BucketMap(config.queueBucket);
    this.PlayheadBuckets = new BucketMap(config.playheadBucket);
    this.DriftBuckets = new BucketMap([3, 0.2]);
  }

  /** Subscribes to the Bus and starts the idle sweeper and the timers. */
  Start(): void {
    this.Unsubscribe = this.BusRef.Subscribe(TOPIC_ORCHESTRATOR, (m) => this.OnMessage(m));
    this.Timers.Start((t) => this.OnTimer(t));
    this.Store.OnDataLoss?.((ids) => void this.RebuildFromLocal(ids));
    this.Sweeper = setInterval(() => void this.SweepIdle().catch((e: unknown) => log('warn', 'room.sweep_failed', { err: String(e).slice(0, 120) })), this.Config.sweepIntervalMs);
    this.Sweeper.unref();
    if (this.Metrics) {
      const metrics = this.Metrics;
      this.Gauges = setInterval(() => {
        this.Store.CountRooms().then((n) => metrics.RoomsActive.set(n), () => undefined);
      }, 5000);
      this.Gauges.unref();
    }
  }

  /** Stops timers and the subscription. */
  Stop(): void {
    this.Unsubscribe?.();
    if (this.Sweeper) clearInterval(this.Sweeper);
    if (this.Gauges) clearInterval(this.Gauges);
    this.Timers.Stop();
    for (const w of this.Reactions.values()) clearTimeout(w.timer);
    this.Reactions.clear();
  }

  /** The limits clients see in welcome and GET /meta. */
  Limits(): Limits {
    const c = this.Config;
    return {
      queue_max: c.queueMax,
      chat_backfill: c.chatBackfill,
      chat_max_chars: c.chatMaxChars,
      participants_max: c.participantsMax,
      max_message_bytes: c.maxMessageBytes,
      reaction_burst: c.reactionBucket[0],
      reaction_per_sec: c.reactionBucket[1],
      chat_burst: c.chatBucket[0],
      chat_per_sec: c.chatBucket[1],
      failover_grace_ms: c.failoverGraceMs,
      idle_ttl_ms: c.idleTtlMs,
      transition_lead_ms: c.transitionLeadMs,
    };
  }

  // ---------------------------------------------------------------------------------------------
  // REST (called by the HTTP router; the events still go out over the Bus)
  // ---------------------------------------------------------------------------------------------

  /** GET /meta (FR-15). */
  Meta(): MetaResponse {
    return {
      service: 'unrecorded-jam',
      server_version: this.Config.serverVersion,
      protocol_versions: [PROTOCOL_VERSION],
      server_time_ms: serverNow(),
      limits: this.Limits(),
      reactions: [...REACTIONS],
    };
  }

  /** POST /v1/rooms (FR-01). Refused while jam_enabled or jam_region_enabled is off (11.7.1). */
  async CreateRoom(roomName: string | undefined): Promise<Outcome<CreateRoomResponse>> {
    if (this.FlagsRef) {
      const f = await this.FlagsRef.Check();
      if (!f.ok) {
        this.Metrics?.FlagRefusals.inc({ where: 'create_room' });
        return fail('rate_limited', 'the Jam is switched off here for now', 60000, 503);
      }
    }
    if ((await this.Store.CountRooms()) >= this.Config.maxRooms) return fail('rate_limited', 'server is at room capacity', undefined, 503);
    const now = serverNow();
    const hostToken = randomSecret();
    const room: RoomRecord = {
      sessionId: randomId(),
      joinToken: randomId(),
      name: cleanText(roomName ?? '', 80) || 'Jam',
      createdAtMs: now,
      lastActivityMs: now,
      hostId: null,
      bHostClaimed: false,
      hostTokenHash: hashSecret(hostToken),
      participants: [],
      firstJoined: [],
      queue: [],
      nowPlaying: null,
      playback: { status: 'stopped', item_id: null, pos_ms: 0, at_server_ms: now },
      chat: [],
      denylist: [],
      admitted: [],
      appliedCommands: [],
      nextItem: 1,
      nextMessage: 1,
      seq: 0,
      stats: emptyStats(),
      hostLostAtMs: null,
    };
    await this.Store.PutRoom(room);
    this.Metrics?.RoomsCreated.inc();
    log('info', 'room.created', { session: room.sessionId });
    return ok({
      session_id: room.sessionId,
      join_token: room.joinToken,
      host_token: hostToken,
      ws_path: `/v1/rooms/${room.sessionId}/ws`,
      join_path: `/v1/join/${room.joinToken}`,
      idle_ttl_ms: this.Config.idleTtlMs,
    });
  }

  /** GET /v1/join/{token} (FR-02). */
  async ResolveJoin(joinToken: string): Promise<Outcome<ResolveJoinResponse>> {
    const id = await this.Store.FindRoomByJoinToken(joinToken);
    const room = id ? await this.Store.GetRoom(id) : null;
    if (!room || room.joinToken !== joinToken) return fail('not_found', 'no such room');
    return ok({
      session_id: room.sessionId,
      room_name: room.name,
      ws_path: `/v1/rooms/${room.sessionId}/ws`,
      participant_count: room.participants.length,
      protocol: 1,
    });
  }

  /** POST /v1/rooms/{id}/queue (FR-04): bearer is a participant_token or the host_token. */
  AddToQueueRest(sessionId: string, bearer: string, track: Track): Promise<Outcome<AddToQueueResponse>> {
    return this.InRoom(sessionId, async (room) => {
      const actor = this.ActorFromBearer(room, bearer, false);
      if (!actor.ok) return actor;
      const r = this.QueueAdd(room, actor.value, track);
      return r.ok ? ok({ item: r.value }) : r;
    });
  }

  /** POST /v1/rooms/{id}/skip (FR-05): host_token only. */
  SkipRest(sessionId: string, bearer: string, fromItemId: string | undefined): Promise<Outcome<SkipResponse>> {
    return this.InRoom(sessionId, async (room) => {
      const actor = this.ActorFromBearer(room, bearer, true);
      if (!actor.ok) return actor;
      const r = this.Playback(room, actor.value, fromItemId === undefined ? { action: 'skip' } : { action: 'skip', from_item_id: fromItemId });
      return r.ok ? ok({ now_playing: room.nowPlaying, playback: room.playback }) : r;
    });
  }

  /** POST /v1/rooms/{id}/transfer-host: host_token only. */
  TransferHostRest(sessionId: string, bearer: string, to: string): Promise<Outcome<TransferHostResponse>> {
    return this.InRoom(sessionId, async (room) => {
      const actor = this.ActorFromBearer(room, bearer, true);
      if (!actor.ok) return actor;
      const r = this.TransferHost(room, actor.value, to);
      return r.ok ? ok({ host_id: to }) : r;
    });
  }

  /**
   * POST /v1/rooms/{id}/drift (11.6.4): a participant's drift and applied-timestamp samples. Feeds
   * the drift histograms only; read-only on the room, so it takes no lock.
   */
  async DriftReportRest(sessionId: string, bearer: string, body: DriftReportRequest): Promise<Outcome<DriftReportResponse>> {
    const room = await this.Store.GetRoom(sessionId);
    if (!room) return fail('not_found', 'no such room');
    const actor = this.ActorFromBearer(room, bearer, false);
    if (!actor.ok) {
      this.Metrics?.DriftReports.inc({ result: actor.code });
      return actor;
    }
    const limited = this.Limit(this.DriftBuckets, room, actor.value, 'drift reports');
    if (limited) {
      this.Metrics?.DriftReports.inc({ result: 'rate_limited' });
      return limited;
    }
    let accepted = 0;
    for (const s of body.samples) {
      // Only samples about the current track count: anything else is stale or made up.
      if (room.nowPlaying?.item_id !== s.item_id) continue;
      this.Metrics?.DriftSeconds.observe(Math.abs(s.drift_ms) / 1000);
      if (s.applied_skew_ms !== undefined) this.Metrics?.TransitionSkewSeconds.observe(Math.abs(s.applied_skew_ms) / 1000);
      accepted++;
    }
    this.Metrics?.DriftReports.inc({ result: 'ok' });
    return ok({ accepted });
  }

  private ActorFromBearer(room: RoomRecord, bearer: string, bHostOnly: boolean): Outcome<Actor> {
    if (!/^[A-Za-z0-9_-]{43}$/.test(bearer)) return fail('unauthorized', 'missing or malformed token');
    const h = hashSecret(bearer);
    if (room.hostId !== null && hashEquals(h, room.hostTokenHash)) return ok({ participantId: room.hostId, connId: null });
    if (bHostOnly) return fail('forbidden', 'host only');
    const p = room.participants.find((x) => hashEquals(h, x.tokenHash));
    if (!p) return fail('unauthorized', 'unknown token');
    return ok({ participantId: p.id, connId: null });
  }

  // ---------------------------------------------------------------------------------------------
  // Bus
  // ---------------------------------------------------------------------------------------------

  private async OnMessage(m: ToOrchestrator): Promise<void> {
    switch (m.kind) {
      case 'join':
        await this.InRoom(m.sessionId, (room) => this.Join(room, m.connId, m.hello, m.reSeq), () => {
          this.Publish({ kind: 'private', sessionId: m.sessionId, connId: m.connId, event: { type: 'error', payload: { code: 'not_found', message: 'no such room', re_seq: m.reSeq } } });
          this.Publish({ kind: 'close', sessionId: m.sessionId, connId: m.connId, code: CLOSE_ROOM_CLOSED, reason: 'no such room' });
        }, true).catch((e: unknown) => this.Failed(m.sessionId, m.connId, m.reSeq, 'join', e));
        return;
      case 'command':
        if (this.Store.Peek && (m.message.type === 'playhead' || m.message.type === 'reaction')) {
          const bDone = await this.FastVolatile(m).catch(() => false);
          if (bDone) return;
        }
        await this.InRoom(m.sessionId, (room) => this.Command(room, m.connId, m.participantId, m.message, m.receivedAtMs), undefined, true)
          .catch((e: unknown) => this.Failed(m.sessionId, m.connId, m.message.seq, m.message.type, e));
        return;
      case 'disconnect':
        await this.InRoom(m.sessionId, (room) => this.Disconnect(room, m.connId, m.participantId)).catch((e: unknown) => this.Failed(m.sessionId, null, 0, 'disconnect', e));
        return;
      case 'rollcall_reply': {
        const rc = this.RollCalls.get(m.requestId);
        if (!rc) return;
        rc.maxSeq = Math.max(rc.maxSeq, m.seq);
        for (const member of m.members.slice(0, this.Config.participantsMax * 2)) {
          const prev = rc.members.get(member.participantId);
          if (!prev || prev.attachedAtMs < member.attachedAtMs) rc.members.set(member.participantId, member);
        }
        return;
      }
      default: {
        // Compile time: a new ToOrchestrator kind fails here until it is handled. Run time: a newer
        // gateway in a rolling upgrade can still send one, so it is logged and dropped.
        const unknown: never = m;
        log('warn', 'orchestrator.unknown_bus_message', { kind: String((unknown as { kind?: unknown }).kind).slice(0, 32) });
        return;
      }
    }
  }

  /** A command the store or the Bus couldn't complete: tell the client to retry. */
  private Failed(sessionId: string, connId: string | null, reSeq: number, what: string, e: unknown): void {
    log('warn', 'orchestrator.failed', { session: sessionId, what, err: String(e).slice(0, 160) });
    this.Metrics?.Commands.inc({ type: what, result: 'internal' });
    if (connId) this.Publish({ kind: 'private', sessionId, connId, event: { type: 'error', payload: { code: 'internal', message: 'try again', re_seq: reSeq, retry_after_ms: 1000 } } });
  }

  /**
   * Loads the room under its lock, runs fn, saves the room, then publishes what fn produced
   * (write-then-broadcast). If the room is missing and the store can lose data, a gateway-driven
   * call (bRebuild) tries the minimal reconstruction first (11.4.3).
   */
  private InRoom<T>(sessionId: string, fn: (room: RoomRecord) => Promise<Outcome<T>> | Outcome<T> | Promise<void> | void, onMissing?: () => void, bRebuild = false): Promise<Outcome<T>> {
    return this.Locks.Run(sessionId, async () => {
      let room = await this.Store.GetRoom(sessionId);
      const box: ToGateway[] = [];
      if (!room && bRebuild && this.Store.bCanLoseData) room = await this.Rebuild(sessionId, box);
      if (!room) {
        onMissing?.();
        return fail('not_found', 'no such room');
      }
      this.Outboxes.set(room, box);
      let out: Outcome<T> | void;
      try {
        this.CatchUpGrace(room);
        out = await fn(room);
        await this.Store.PutRoom(room);
      } catch (e) {
        this.Store.Invalidate?.(sessionId);
        throw e;
      } finally {
        this.Outboxes.delete(room);
      }
      for (const m of box) this.Publish(m);
      this.PublishedSeq.set(sessionId, room.seq);
      if (this.PublishedSeq.size > 20000) this.PublishedSeq.clear();
      return (out ?? ok(undefined as T)) as Outcome<T>;
    });
  }

  private Publish(m: ToGateway): void {
    if (m.kind === 'broadcast') m.sentAtMs = serverNow();
    this.BusRef.Publish(TOPIC_GATEWAY, m);
  }

  /** Queues a message for after the room's write, or publishes now outside InRoom. */
  private Emit(room: RoomRecord, m: ToGateway): void {
    const box = this.Outboxes.get(room);
    if (box) box.push(m);
    else this.Publish(m);
  }

  /**
   * The seq a message that doesn't advance it should carry. Inside an outbox it is the room's
   * current value (it is published after the state events before it). Outside (the volatile fast
   * path) it is the last value this instance published: the room object may be in the middle of a
   * locked change whose events have not left yet, and a higher seq would look like a gap.
   */
  private CurrentSeq(room: RoomRecord): number {
    if (this.Outboxes.has(room)) return room.seq;
    return Math.min(room.seq, this.PublishedSeq.get(room.sessionId) ?? room.seq);
  }

  private Broadcast(room: RoomRecord, event: OutEvent, exceptConnId?: string): void {
    const bVolatile = VOLATILE_EVENTS.has(event.type);
    if (!bVolatile) room.seq++;
    const m: ToGateway = { kind: 'broadcast', sessionId: room.sessionId, seq: bVolatile ? this.CurrentSeq(room) : room.seq, event };
    if (exceptConnId !== undefined) m.exceptConnId = exceptConnId;
    this.Emit(room, m);
  }

  private Private(room: RoomRecord, connId: string, event: OutEvent): void {
    this.Emit(room, { kind: 'private', sessionId: room.sessionId, connId, seq: this.CurrentSeq(room), event });
  }

  /**
   * Host pulses and reactions on a store that can Peek (Redis): no lease, no write. They change no
   * durable state (the reaction rollup is a HINCRBY outside the record), so they are authorised
   * against a local copy at most 2 s old and published directly. A pulse that would refresh the
   * room's activity (older than 10 s) takes the locked path, as does a room this instance lacks.
   * In the load test these were three quarters of all commands (ADR-0091).
   */
  private async FastVolatile(m: Extract<ToOrchestrator, { kind: 'command' }>): Promise<boolean> {
    const room = this.Store.Peek!(m.sessionId, 2000) ?? (await this.Store.GetRoom(m.sessionId));
    if (!room) return false;
    if (m.message.type === 'playhead' && serverNow() - room.lastActivityMs > 10000) return false;
    const p = room.participants.find((x) => x.id === m.participantId);
    if (!p || p.connId !== m.connId) return true; // stale connection
    const actor: Actor = { participantId: p.id, connId: m.connId };
    const r = m.message.type === 'reaction' ? this.Reaction(room, actor, m.message.payload.emoji) : m.message.type === 'playhead' ? this.Playhead(room, actor, m.message.payload) : null;
    if (!r) return false;
    this.Observe(m.message.type, r.ok ? 'ok' : r.code, m.receivedAtMs);
    if (!r.ok) {
      const payload = { code: r.code, message: r.message, re_seq: m.message.seq } as { code: ErrorCode; message: string; re_seq: number; retry_after_ms?: number };
      if (r.retryAfterMs !== undefined) payload.retry_after_ms = r.retryAfterMs;
      this.Private(room, m.connId, { type: 'error', payload });
    }
    return true;
  }

  private Close(room: RoomRecord, connId: string, code: number, reason: string): void {
    this.Emit(room, { kind: 'close', sessionId: room.sessionId, connId, code, reason });
  }

  private Reject(room: RoomRecord, connId: string, code: ErrorCode, message: string, reSeq: number, closeCode: number): void {
    this.Private(room, connId, { type: 'error', payload: { code, message, re_seq: reSeq } });
    this.Close(room, connId, closeCode, code);
  }

  // ---------------------------------------------------------------------------------------------
  // Join, leave, disconnect, failover
  // ---------------------------------------------------------------------------------------------

  private Join(room: RoomRecord, connId: string, hello: VerifiedHello, reSeq: number): void {
    // The current link admits any key; an earlier link only a key admitted with it (M10-46).
    const pid = participantIdFor(room.sessionId, hello.publicKey);
    const presentedHash = hashSecret(hello.joinToken);
    if (!admitsJoinToken(room, pid, presentedHash)) {
      this.Reject(room, connId, 'not_found', 'no such room', reSeq, CLOSE_ROOM_CLOSED);
      return;
    }
    if (room.denylist.includes(hello.publicKey)) {
      this.Reject(room, connId, 'denied', 'you were removed from this room', reSeq, CLOSE_KICKED);
      return;
    }
    const displayName = cleanText(hello.displayName, 64);
    if (displayName === '') {
      this.Reject(room, connId, 'bad_request', 'display name is empty', reSeq, CLOSE_HANDSHAKE_FAILED);
      return;
    }
    const existing = room.participants.find((p) => p.id === pid);
    if (!existing && room.participants.length >= this.Config.participantsMax) {
      this.Reject(room, connId, 'room_full', 'room is full', reSeq, CLOSE_HANDSHAKE_FAILED);
      return;
    }

    // Host seat: the creator claims it with the host_token on its first hello.
    let bClaim = false;
    if (hello.hostToken !== undefined) {
      if (!hashEquals(hashSecret(hello.hostToken), room.hostTokenHash)) {
        this.Reject(room, connId, 'unauthorized', 'bad host token', reSeq, CLOSE_HANDSHAKE_FAILED);
        return;
      }
      if (room.bHostClaimed && room.hostId !== pid) {
        this.Reject(room, connId, 'forbidden', 'host token is bound to another key', reSeq, CLOSE_HANDSHAKE_FAILED);
        return;
      }
      if (!room.bHostClaimed) bClaim = true;
    }

    const now = serverNow();
    let first = room.firstJoined.find((f) => f.id === pid);
    if (!first) {
      first = { id: pid, atMs: now };
      room.firstJoined.push(first);
      if (room.firstJoined.length > 500) room.firstJoined.shift();
    }
    const participantToken = randomSecret();
    const rec: ParticipantRecord = {
      id: pid,
      publicKey: hello.publicKey,
      displayName,
      joinedAtMs: first.atMs,
      connId,
      tokenHash: hashSecret(participantToken),
    };
    const avatar = allowImageUrl(hello.avatarUrl);
    if (avatar) rec.avatarUrl = avatar;
    const channel = allowChannelId(hello.channelId);
    if (channel) rec.channelId = channel;

    if (existing) {
      // Same key on a new connection: take over seamlessly, no presence events.
      if (existing.connId !== connId) this.Close(room, existing.connId, CLOSE_REPLACED, 'replaced by a newer connection');
      room.participants[room.participants.indexOf(existing)] = rec;
    } else {
      room.participants.push(rec);
    }
    rememberAdmitted(room, pid, presentedHash);
    room.lastActivityMs = now;
    room.stats.peakParticipants = Math.max(room.stats.peakParticipants, room.participants.length);

    // Becoming host: creator claim, a hostless room, or the host back within its grace period.
    let hostReason: 'claimed' | null = null;
    if (bClaim) {
      room.bHostClaimed = true;
      room.hostId = pid;
    } else if (room.bHostClaimed && room.hostId === null) {
      room.hostId = pid;
      hostReason = 'claimed';
    }
    if (room.hostId === pid) this.CancelGrace(room);

    this.Emit(room, { kind: 'attach', connId, sessionId: room.sessionId, participantId: pid });
    this.Private(room, connId, {
      type: 'welcome',
      payload: {
        session_id: room.sessionId,
        participant_id: pid,
        participant_token: participantToken,
        is_host: room.hostId === pid,
        server_time_ms: now,
        limits: this.Limits(),
      },
    });
    if (!existing) this.Broadcast(room, { type: 'participant_joined', payload: { participant: this.PublicParticipant(rec) } }, connId);
    if (hostReason) {
      const token = this.RotateHostToken(room);
      this.CountHostChange(room, 'claimed');
      this.Broadcast(room, { type: 'host_changed', payload: { host_id: pid, previous_host_id: null, reason: 'claimed' } });
      this.Private(room, connId, { type: 'host_granted', payload: { host_token: token, reason: 'failover', message: DJ_MESSAGE } });
    }
    this.Private(room, connId, { type: 'state_snapshot', payload: { room: this.Snapshot(room) } });
    log('info', 'room.joined', { session: room.sessionId, pid, rejoin: existing !== undefined, participants: room.participants.length });
  }

  private Disconnect(room: RoomRecord, connId: string, pid: string): void {
    const p = room.participants.find((x) => x.id === pid);
    if (!p || p.connId !== connId) return; // replaced, kicked or left already
    this.RemoveParticipant(room, p, 'disconnected');
    if (room.hostId === pid) this.StartGrace(room);
  }

  /**
   * A gateway died without saying goodbye (cluster/Reaper.ts): everyone it served is
   * disconnected, and a host among them gets the usual grace period to come back elsewhere.
   */
  async ReapGateway(sessionId: string, gatewayId: string): Promise<void> {
    await this.InRoom(sessionId, (room) => {
      for (const p of room.participants.filter((x) => x.connId.startsWith(`${gatewayId}.`))) {
        this.RemoveParticipant(room, p, 'disconnected');
        if (room.hostId === p.id) this.StartGrace(room);
      }
    });
  }

  private RemoveParticipant(room: RoomRecord, p: ParticipantRecord, reason: 'left' | 'disconnected' | 'kicked'): void {
    room.participants = room.participants.filter((x) => x !== p);
    const key = `${room.sessionId}:${p.id}`;
    this.ReactionBuckets.Delete(key);
    this.ChatBuckets.Delete(key);
    this.QueueBuckets.Delete(key);
    this.PlayheadBuckets.Delete(key);
    this.Broadcast(room, { type: 'participant_left', payload: { participant_id: p.id, reason } });
  }

  private StartGrace(room: RoomRecord): void {
    room.hostLostAtMs = serverNow();
    this.Timers.Schedule(GRACE, room.sessionId, this.Config.failoverGraceMs);
  }

  private CancelGrace(room: RoomRecord): void {
    room.hostLostAtMs = null;
    this.Timers.Cancel(GRACE, room.sessionId);
  }

  /**
   * The grace timer. Rejects when the room couldn't be loaded or saved, so the TimerService
   * delivers it again (ADR-0239); running it twice is harmless, it checks the state first.
   */
  private async OnTimer(t: DueTimer): Promise<void> {
    if (t.kind !== GRACE) return;
    try {
      await this.InRoom(t.sessionId, (room) => {
        // The host may have come back, left (handing over) or been replaced meanwhile.
        if (room.hostId === null || room.participants.some((p) => p.id === room.hostId)) return;
        this.Failover(room, 'failover');
      });
    } catch (e) {
      log('warn', 'room.failover_failed', { session: t.sessionId, err: String(e).slice(0, 120) });
      throw e;
    }
  }

  /**
   * Catches up a failover whose grace timer never fired (its write was lost with the process that
   * made it): a room whose host has been gone for longer than the grace, plus slack for the timer's
   * own poll, fails over on its next locked access (ADR-0239).
   */
  private CatchUpGrace(room: RoomRecord): void {
    if (room.hostLostAtMs === null || room.hostId === null) return;
    if (room.participants.some((p) => p.id === room.hostId)) return;
    if (serverNow() - room.hostLostAtMs < this.Config.failoverGraceMs + GRACE_CATCH_UP_SLACK_MS) return;
    log('warn', 'room.failover_caught_up', { session: room.sessionId });
    this.Timers.Cancel(GRACE, room.sessionId);
    this.Failover(room, 'failover');
  }

  /** FR-09: the earliest joiner still connected becomes host; nobody left means no host. */
  private Failover(room: RoomRecord, reason: 'failover' | 'host_left'): void {
    const previous = room.hostId;
    const next = [...room.participants].filter((p) => p.id !== previous).sort((a, b) => a.joinedAtMs - b.joinedAtMs)[0];
    room.hostId = next ? next.id : null;
    const token = this.RotateHostToken(room);
    if (reason === 'failover') {
      room.stats.failovers++;
      if (room.hostLostAtMs !== null) this.Metrics?.FailoverSeconds.observe((serverNow() - room.hostLostAtMs) / 1000);
    }
    room.hostLostAtMs = null;
    this.CountHostChange(room, reason);
    this.Broadcast(room, { type: 'host_changed', payload: { host_id: room.hostId, previous_host_id: previous, reason } });
    if (next) this.Private(room, next.connId, { type: 'host_granted', payload: { host_token: token, reason, message: DJ_MESSAGE } });
    log('info', 'room.host_failover', { session: room.sessionId, reason, has_host: next !== undefined });
  }

  private CountHostChange(room: RoomRecord, reason: string): void {
    room.stats.hostChanges++;
    this.Metrics?.HostChanges.inc({ reason });
  }

  private RotateHostToken(room: RoomRecord): string {
    const token = randomSecret();
    room.hostTokenHash = hashSecret(token);
    return token;
  }

  // ---------------------------------------------------------------------------------------------
  // Commands
  // ---------------------------------------------------------------------------------------------

  private Command(room: RoomRecord, connId: string, pid: string, message: ClientMessage, receivedAtMs?: number): void {
    const p = room.participants.find((x) => x.id === pid);
    if (!p || p.connId !== connId) return; // stale connection
    const actor: Actor = { participantId: pid, connId };
    const reSeq = message.seq;
    // ADR-0239: a command re-sent under the same cmd_id (lost ack, internal error) is acked again,
    // never applied twice. The id is recorded in the room record, in the same write as the change.
    const cmdId = message.type === 'queue_add' || message.type === 'chat' ? message.payload.cmd_id : undefined;
    if (cmdId !== undefined && room.appliedCommands.some((a) => a.by === pid && a.id === cmdId)) {
      this.Observe(message.type, 'duplicate', receivedAtMs);
      this.Private(room, connId, { type: 'ack', payload: { re_seq: reSeq } });
      return;
    }
    let r: Outcome<unknown>;
    let bAck = true;
    switch (message.type) {
      case 'resync':
        this.Private(room, connId, { type: 'state_snapshot', payload: { room: this.Snapshot(room) } });
        this.Observe(message.type, 'ok', receivedAtMs);
        return;
      case 'queue_add': r = this.QueueAdd(room, actor, message.payload.track); break;
      case 'queue_remove': r = this.QueueRemove(room, actor, message.payload.item_id); break;
      case 'queue_move': r = this.QueueMove(room, actor, message.payload.item_id, message.payload.to_index); break;
      case 'playback': r = this.Playback(room, actor, message.payload); break;
      case 'playhead': r = this.Playhead(room, actor, message.payload); bAck = false; break;
      case 'reaction': r = this.Reaction(room, actor, message.payload.emoji); bAck = false; break;
      case 'chat': r = this.Chat(room, p, message.payload.text); break;
      case 'transfer_host': r = this.TransferHost(room, actor, message.payload.to_participant_id); break;
      case 'kick': r = this.Kick(room, actor, message.payload.participant_id); break;
      case 'rotate_join_token': r = this.RotateJoinToken(room, actor); break;
      case 'leave': this.Leave(room, p); this.Observe(message.type, 'ok', receivedAtMs); return;
      case 'hello':
      case 'server_auth':
      case 'ping':
        return; // handled by the gateway
    }
    this.Observe(message.type, r.ok ? 'ok' : r.code, receivedAtMs);
    if (!r.ok) {
      const payload = { code: r.code, message: r.message, re_seq: reSeq } as { code: ErrorCode; message: string; re_seq: number; retry_after_ms?: number };
      if (r.retryAfterMs !== undefined) payload.retry_after_ms = r.retryAfterMs;
      this.Private(room, connId, { type: 'error', payload });
      return;
    }
    room.lastActivityMs = serverNow();
    if (cmdId !== undefined) {
      room.appliedCommands.push({ by: pid, id: cmdId });
      while (room.appliedCommands.length > APPLIED_COMMANDS_MAX) room.appliedCommands.shift();
    }
    if (bAck) this.Private(room, connId, { type: 'ack', payload: { re_seq: reSeq } });
  }

  private Observe(type: string, result: string, receivedAtMs?: number): void {
    if (!this.Metrics) return;
    this.Metrics.Commands.inc({ type, result });
    if (receivedAtMs !== undefined) this.Metrics.CommandSeconds.observe({ type }, Math.max(0, serverNow() - receivedAtMs) / 1000);
  }

  private RequireHost(room: RoomRecord, actor: Actor): Failure | null {
    return room.hostId === actor.participantId ? null : fail('forbidden', 'host only');
  }

  private Limit(buckets: BucketMap, room: RoomRecord, actor: Actor, what: string): Failure | null {
    const wait = buckets.Take(`${room.sessionId}:${actor.participantId}`);
    if (wait === 0) return null;
    this.Metrics?.RateLimited.inc({ what: what.replace(/ /g, '_') });
    return fail('rate_limited', `too many ${what}`, wait);
  }

  /** FR-04 and FR-13. */
  private QueueAdd(room: RoomRecord, actor: Actor, track: Track): Outcome<QueueItem> {
    const limited = this.Limit(this.QueueBuckets, room, actor, 'queue adds');
    if (limited) return limited;
    if (room.queue.length >= this.Config.queueMax) return fail('queue_full', `the queue holds at most ${this.Config.queueMax} tracks`);
    const title = cleanText(track.title, 200);
    if (title === '') return fail('bad_request', 'track title is empty');
    const clean: Track = { video_id: track.video_id, title, artist: cleanText(track.artist, 200), duration_ms: track.duration_ms };
    if (track.album !== undefined) clean.album = cleanText(track.album, 200);
    const thumb = allowImageUrl(track.thumbnail_url);
    if (thumb) clean.thumbnail_url = thumb;
    const now = serverNow();
    const item: QueueItem = { item_id: `q${room.nextItem++}`, track: clean, added_by: actor.participantId, added_at_ms: now };
    room.queue.push(item);
    room.lastActivityMs = now;
    room.stats.queueAdds++;
    this.Broadcast(room, { type: 'state_delta', payload: { op: 'queue_add', item, index: room.queue.length - 1 } });
    return ok(item);
  }

  /** FR-05. */
  private QueueRemove(room: RoomRecord, actor: Actor, itemId: string): Outcome<null> {
    const denied = this.RequireHost(room, actor);
    if (denied) return denied;
    const i = room.queue.findIndex((q) => q.item_id === itemId);
    if (i < 0) return fail('not_found', 'no such queue item');
    room.queue.splice(i, 1);
    this.Broadcast(room, { type: 'state_delta', payload: { op: 'queue_remove', item_id: itemId } });
    return ok(null);
  }

  /** FR-05. */
  private QueueMove(room: RoomRecord, actor: Actor, itemId: string, toIndex: number): Outcome<null> {
    const denied = this.RequireHost(room, actor);
    if (denied) return denied;
    const i = room.queue.findIndex((q) => q.item_id === itemId);
    if (i < 0) return fail('not_found', 'no such queue item');
    const [item] = room.queue.splice(i, 1);
    const to = Math.min(toIndex, room.queue.length);
    room.queue.splice(to, 0, item!);
    this.Broadcast(room, { type: 'state_delta', payload: { op: 'queue_move', item_id: itemId, to_index: to } });
    return ok(null);
  }

  private PositionAt(room: RoomRecord, t: number): number {
    const pb = room.playback;
    const dur = room.nowPlaying?.track.duration_ms ?? 0;
    if (pb.status !== 'playing' || t <= pb.at_server_ms) return pb.pos_ms;
    return Math.min(dur, pb.pos_ms + (t - pb.at_server_ms));
  }

  /** FR-05/06: play, pause, seek, skip. */
  private Playback(room: RoomRecord, actor: Actor, cmd: { action: 'play' | 'pause' | 'seek' | 'skip'; pos_ms?: number; from_item_id?: string }): Outcome<null> {
    const denied = this.RequireHost(room, actor);
    if (denied) return denied;
    const now = serverNow();
    const start = now + this.Config.transitionLeadMs;
    const cur = room.nowPlaying;
    const clamp = (ms: number): number => Math.min(ms, cur?.track.duration_ms ?? 0);
    let next: Playback;
    switch (cmd.action) {
      case 'skip':
        if (cmd.from_item_id !== undefined && cmd.from_item_id !== cur?.item_id) return ok(null); // already advanced
        this.Advance(room, start);
        return ok(null);
      case 'play':
        if (!cur) {
          if (room.queue.length === 0) return fail('conflict', 'nothing to play');
          this.Advance(room, start);
          return ok(null);
        }
        next = { status: 'playing', item_id: cur.item_id, pos_ms: clamp(cmd.pos_ms ?? this.PositionAt(room, now)), at_server_ms: start };
        break;
      case 'pause':
        if (!cur) return fail('conflict', 'nothing is playing');
        next = { status: 'paused', item_id: cur.item_id, pos_ms: clamp(cmd.pos_ms ?? this.PositionAt(room, now)), at_server_ms: now };
        break;
      case 'seek':
        if (!cur) return fail('conflict', 'nothing is playing');
        if (cmd.pos_ms === undefined) return fail('bad_request', 'seek needs pos_ms');
        next = { status: room.playback.status === 'playing' ? 'playing' : 'paused', item_id: cur.item_id, pos_ms: clamp(cmd.pos_ms), at_server_ms: room.playback.status === 'playing' ? start : now };
        break;
    }
    room.playback = next;
    this.Broadcast(room, { type: 'state_delta', payload: { op: 'playback', playback: next } });
    return ok(null);
  }

  /** Moves the queue head to now playing, starting at `start`; an empty queue stops. */
  private Advance(room: RoomRecord, start: number): void {
    const head = room.queue.shift() ?? null;
    if (head) {
      this.Broadcast(room, { type: 'state_delta', payload: { op: 'queue_remove', item_id: head.item_id } });
      room.stats.plays.push({ videoId: head.track.video_id, atMs: start });
      if (room.stats.plays.length > STATS_PLAYS_MAX) room.stats.plays.shift();
    }
    room.nowPlaying = head;
    room.playback = head
      ? { status: 'playing', item_id: head.item_id, pos_ms: 0, at_server_ms: start }
      : { status: 'stopped', item_id: null, pos_ms: 0, at_server_ms: serverNow() };
    this.Broadcast(room, { type: 'state_delta', payload: { op: 'now_playing', now_playing: head, playback: room.playback } });
  }

  /** Host pulse (FR-06), fanned out to everyone but the host. */
  private Playhead(room: RoomRecord, actor: Actor, ph: { item_id: string; pos_ms: number; sampled_at_server_ms: number; playing: boolean }): Outcome<null> {
    const denied = this.RequireHost(room, actor);
    if (denied) return denied;
    const limited = this.Limit(this.PlayheadBuckets, room, actor, 'playhead pulses');
    if (limited) return limited;
    if (room.nowPlaying?.item_id !== ph.item_id) return ok(null); // stale pulse from before a skip
    const received = serverNow();
    void this.Store.SetPlayhead(room.sessionId, { itemId: ph.item_id, posMs: ph.pos_ms, sampledAtServerMs: ph.sampled_at_server_ms, receivedMs: received, bPlaying: ph.playing }).catch(() => undefined);
    this.Broadcast(
      room,
      { type: 'playhead', payload: { item_id: ph.item_id, pos_ms: ph.pos_ms, sampled_at_server_ms: ph.sampled_at_server_ms, server_received_ms: received, playing: ph.playing } },
      actor.connId ?? undefined,
    );
    return ok(null);
  }

  /** FR-07: rate-limited, aggregated into reaction_burst per window. */
  private Reaction(room: RoomRecord, actor: Actor, emoji: ReactionEmoji): Outcome<null> {
    const limited = this.Limit(this.ReactionBuckets, room, actor, 'reactions');
    if (limited) return limited;
    let w = this.Reactions.get(room.sessionId);
    if (!w) {
      const sessionId = room.sessionId;
      const timer = setTimeout(() => {
        if (this.Store.Peek) {
          // Fast path: a volatile broadcast needs the room's seq, not its lock.
          const peeked = this.Store.Peek(sessionId, 2000);
          const load = peeked ? Promise.resolve(peeked) : this.Store.GetRoom(sessionId);
          void load.then((r) => (r ? this.FlushReactions(r) : this.Reactions.delete(sessionId)), () => this.Reactions.delete(sessionId));
          return;
        }
        void this.InRoom(sessionId, (r) => this.FlushReactions(r)).catch(() => this.Reactions.delete(sessionId));
      }, this.Config.reactionWindowMs);
      timer.unref();
      w = { timer, counts: new Map() };
      this.Reactions.set(sessionId, w);
    }
    const e = w.counts.get(emoji) ?? { count: 0, from: new Set<string>() };
    e.count++;
    if (e.from.size < 10) e.from.add(actor.participantId);
    w.counts.set(emoji, e);
    // The Postgres rollup: one counter per minute and emoji (in Redis, a hash outside the record).
    const minuteMs = Math.floor(serverNow() / 60000) * 60000;
    if (this.Store.AddReaction) {
      this.Store.AddReaction(room.sessionId, minuteMs, emoji).catch(() => undefined);
      return ok(null);
    }
    const rs = room.stats.reactions;
    let bucket: { minuteMs: number; emoji: string; count: number } | undefined;
    for (let i = rs.length - 1; i >= 0 && rs[i]!.minuteMs === minuteMs; i--) if (rs[i]!.emoji === emoji) bucket = rs[i];
    if (bucket) bucket.count++;
    else if (rs.length < STATS_REACTION_BUCKETS_MAX) rs.push({ minuteMs, emoji, count: 1 });
    return ok(null);
  }

  private FlushReactions(room: RoomRecord): void {
    const w = this.Reactions.get(room.sessionId);
    this.Reactions.delete(room.sessionId);
    if (!w || w.counts.size === 0) return;
    const reactions = [...w.counts.entries()].map(([emoji, v]) => ({ emoji: emoji as ReactionEmoji, count: v.count, from: [...v.from] }));
    this.Broadcast(room, { type: 'reaction_burst', payload: { window_ms: this.Config.reactionWindowMs, reactions } });
  }

  /** FR-08: rate-limited, cleaned, kept in a 50-message ring for the join backfill. */
  private Chat(room: RoomRecord, p: ParticipantRecord, text: string): Outcome<null> {
    const limited = this.Limit(this.ChatBuckets, room, { participantId: p.id, connId: p.connId }, 'chat messages');
    if (limited) return limited;
    const clean = cleanText(text, this.Config.chatMaxChars, true);
    if (clean === '') return fail('bad_request', 'empty message');
    const message = { message_id: `m${room.nextMessage++}`, participant_id: p.id, display_name: p.displayName, text: clean, sent_at_ms: serverNow() };
    room.chat.push(message);
    while (room.chat.length > this.Config.chatBackfill) room.chat.shift();
    room.stats.chatMessages++;
    this.Broadcast(room, { type: 'chat_message', payload: { message } });
    return ok(null);
  }

  private TransferHost(room: RoomRecord, actor: Actor, to: string): Outcome<null> {
    const denied = this.RequireHost(room, actor);
    if (denied) return denied;
    if (to === actor.participantId) return fail('bad_request', 'already host');
    const target = room.participants.find((p) => p.id === to);
    if (!target) return fail('not_found', 'no such participant');
    const previous = room.hostId;
    room.hostId = to;
    const token = this.RotateHostToken(room);
    this.CountHostChange(room, 'transfer');
    this.Broadcast(room, { type: 'host_changed', payload: { host_id: to, previous_host_id: previous, reason: 'transfer' } });
    this.Private(room, target.connId, { type: 'host_granted', payload: { host_token: token, reason: 'transfer', message: DJ_MESSAGE } });
    return ok(null);
  }

  /** FR-14: remove and denylist the key. */
  private Kick(room: RoomRecord, actor: Actor, target: string): Outcome<null> {
    const denied = this.RequireHost(room, actor);
    if (denied) return denied;
    if (target === actor.participantId) return fail('bad_request', 'cannot kick yourself');
    const p = room.participants.find((x) => x.id === target);
    if (!p) return fail('not_found', 'no such participant');
    if (!room.denylist.includes(p.publicKey)) room.denylist.push(p.publicKey);
    if (room.denylist.length > 1000) room.denylist.shift();
    // No old-link readmission either, even once the key ages out of the denylist (M10-46).
    forgetAdmitted(room, p.id);
    this.RemoveParticipant(room, p, 'kicked');
    this.Reject(room, p.connId, 'denied', 'you were removed from this room', 0, CLOSE_KICKED);
    log('info', 'room.kicked', { session: room.sessionId, pid: p.id });
    return ok(null);
  }

  private RotateJoinToken(room: RoomRecord, actor: Actor): Outcome<null> {
    const denied = this.RequireHost(room, actor);
    if (denied) return denied;
    room.joinToken = randomId();
    if (actor.connId) this.Private(room, actor.connId, { type: 'join_token_rotated', payload: { join_token: room.joinToken } });
    return ok(null);
  }

  /** FR-12: others are unaffected; a leaving host hands over at once. */
  private Leave(room: RoomRecord, p: ParticipantRecord): void {
    this.RemoveParticipant(room, p, 'left');
    room.lastActivityMs = serverNow();
    if (room.hostId === p.id) {
      this.CancelGrace(room);
      this.Failover(room, 'host_left');
    }
    this.Close(room, p.connId, CLOSE_NORMAL, 'left');
  }

  // ---------------------------------------------------------------------------------------------
  // Minimal reconstruction after a lost shard (11.4.3)
  // ---------------------------------------------------------------------------------------------

  /** The store reported lost rooms: put back the local copies this process still holds. */
  private async RebuildFromLocal(ids: string[]): Promise<void> {
    for (const id of ids) {
      await this.Locks.Run(id, async () => {
        if (await this.Store.GetRoom(id)) return;
        if (await this.Store.WasClosed?.(id)) return;
        const copy = this.Store.LocalCopy?.(id);
        if (!copy) return;
        copy.seq += RESYNC_SEQ_JUMP;
        await this.Store.PutRoom(copy);
        // The next volatile message carries the jumped seq, so every client sees the gap and resyncs.
        this.PublishedSeq.set(id, copy.seq);
        this.Metrics?.Reconstructions.inc({ source: 'local_copy' });
        log('warn', 'room.rebuilt', { session: id, source: 'local_copy' });
      }).catch((e: unknown) => log('warn', 'room.rebuild_failed', { session: id, err: String(e).slice(0, 120) }));
    }
  }

  /**
   * A gateway spoke for a room the store doesn't have. If it wasn't closed on purpose, rebuild it:
   * from this process's local copy if there is one, otherwise from a roll call of the gateways
   * (participants and a host only: queue, chat and playback are gone, the join link is rotated).
   */
  private async Rebuild(sessionId: string, box: ToGateway[]): Promise<RoomRecord | null> {
    if (await this.Store.WasClosed?.(sessionId)) return null;
    const copy = this.Store.LocalCopy?.(sessionId);
    if (copy) {
      copy.seq += RESYNC_SEQ_JUMP;
      this.Metrics?.Reconstructions.inc({ source: 'local_copy' });
      log('warn', 'room.rebuilt', { session: sessionId, source: 'local_copy' });
      return copy;
    }
    const requestId = randomId();
    const rc: RollCall = { members: new Map(), maxSeq: 0 };
    this.RollCalls.set(requestId, rc);
    try {
      this.Publish({ kind: 'rollcall', sessionId, requestId, replyTo: this.InstanceId });
      await new Promise((r) => setTimeout(r, this.RollCallWaitMs));
    } finally {
      this.RollCalls.delete(requestId);
    }
    if (rc.members.size === 0) return null;
    const now = serverNow();
    const members = [...rc.members.values()].sort((a, b) => a.attachedAtMs - b.attachedAtMs).slice(0, this.Config.participantsMax);
    const participants: ParticipantRecord[] = [];
    const admittedFromRollCall: RoomRecord['admitted'] = [];
    for (const m of members) {
      const pid = participantIdFor(sessionId, m.hello.publicKey);
      if (pid !== m.participantId) continue; // a gateway can't vouch for an id the key doesn't give
      if (typeof m.joinTokenHash === 'string' && /^[0-9a-f]{64}$/.test(m.joinTokenHash)) admittedFromRollCall.push({ id: pid, joinTokenHash: m.joinTokenHash });
      const rec: ParticipantRecord = { id: pid, publicKey: m.hello.publicKey, displayName: cleanText(m.hello.displayName, 64) || 'Guest', joinedAtMs: m.attachedAtMs, connId: m.connId, tokenHash: hashSecret(randomSecret()) };
      const avatar = allowImageUrl(m.hello.avatarUrl);
      if (avatar) rec.avatarUrl = avatar;
      const channel = allowChannelId(m.hello.channelId);
      if (channel) rec.channelId = channel;
      participants.push(rec);
    }
    const host = participants[0];
    if (!host) return null;
    const hostToken = randomSecret();
    const room: RoomRecord = {
      sessionId,
      joinToken: randomId(),
      name: 'Jam',
      createdAtMs: now,
      lastActivityMs: now,
      hostId: host.id,
      bHostClaimed: true,
      hostTokenHash: hashSecret(hostToken),
      participants,
      firstJoined: participants.map((p) => ({ id: p.id, atMs: p.joinedAtMs })),
      queue: [],
      nowPlaying: null,
      playback: { status: 'stopped', item_id: null, pos_ms: 0, at_server_ms: now },
      chat: [],
      denylist: [],
      // The link rotates below; the members keep the link they joined with (M10-46).
      admitted: admittedFromRollCall,
      appliedCommands: [],
      nextItem: 1,
      nextMessage: 1,
      seq: rc.maxSeq + RESYNC_SEQ_JUMP,
      stats: emptyStats(),
      hostLostAtMs: null,
    };
    room.stats.peakParticipants = participants.length;
    // The seq jump makes every client resync; the host gets its new token and share link.
    room.seq++;
    box.push({ kind: 'broadcast', sessionId, seq: room.seq, event: { type: 'host_changed', payload: { host_id: host.id, previous_host_id: null, reason: 'failover' } } });
    box.push({ kind: 'private', sessionId, connId: host.connId, seq: room.seq, event: { type: 'host_granted', payload: { host_token: hostToken, reason: 'failover', message: DJ_MESSAGE } } });
    box.push({ kind: 'private', sessionId, connId: host.connId, seq: room.seq, event: { type: 'join_token_rotated', payload: { join_token: room.joinToken } } });
    this.Metrics?.Reconstructions.inc({ source: 'rollcall' });
    log('warn', 'room.rebuilt', { session: sessionId, source: 'rollcall', participants: participants.length });
    return room;
  }

  // ---------------------------------------------------------------------------------------------
  // Snapshot and expiry
  // ---------------------------------------------------------------------------------------------

  private PublicParticipant(p: ParticipantRecord): RoomState['participants'][number] {
    const out: RoomState['participants'][number] = { participant_id: p.id, display_name: p.displayName, joined_at_ms: p.joinedAtMs };
    if (p.avatarUrl) out.avatar_url = p.avatarUrl;
    if (p.channelId) out.channel_id = p.channelId;
    return out;
  }

  /** FR-11: the full state a late joiner needs, with the chat backfill. */
  private Snapshot(room: RoomRecord): RoomState {
    return {
      session_id: room.sessionId,
      name: room.name,
      host_id: room.hostId,
      participants: room.participants.map((p) => this.PublicParticipant(p)),
      now_playing: room.nowPlaying,
      queue: room.queue,
      playback: room.playback,
      recent_chat: room.chat.slice(-this.Config.chatBackfill),
      created_at_ms: room.createdAtMs,
    };
  }

  /** FR-10: closes rooms idle for longer than the TTL; their summary goes to the sink (11.3). */
  async SweepIdle(): Promise<number> {
    let closed = 0;
    const now = serverNow();
    const cutoff = now - this.Config.idleTtlMs;
    const ids = this.Store.ListIdleRoomIds ? await this.Store.ListIdleRoomIds(cutoff) : await this.Store.ListRoomIds();
    for (const id of ids) {
      // One room that can't be closed right now (lock busy, store hiccup) must not hold up the rest.
      await this.Locks.Run(id, async () => {
        const room = await this.Store.GetRoom(id);
        if (!room || room.lastActivityMs > cutoff) return;
        if (this.Store.ReadReactions) room.stats.reactions = await this.Store.ReadReactions(id).catch(() => room.stats.reactions);
        await this.Store.DeleteRoom(id);
        this.Timers.Cancel(GRACE, id);
        const w = this.Reactions.get(id);
        if (w) clearTimeout(w.timer);
        this.Reactions.delete(id);
        this.Broadcast(room, { type: 'room_closed', payload: { reason: 'expired' } });
        this.Publish({ kind: 'close_room', sessionId: id, code: CLOSE_ROOM_CLOSED, reason: 'room expired' });
        closed++;
        this.Metrics?.RoomsClosed.inc({ reason: 'expired' });
        log('info', 'room.expired', { session: id });
        if (this.Summaries) {
          try {
            await this.Summaries.Emit(summarise(room, now, 'expired'));
            this.Metrics?.SummariesEmitted.inc({ result: 'ok' });
          } catch {
            this.Metrics?.SummariesEmitted.inc({ result: 'failed' });
          }
        }
      }).catch((e: unknown) => log('warn', 'room.expire_failed', { session: id, err: String(e).slice(0, 120) }));
    }
    return closed;
  }
}
