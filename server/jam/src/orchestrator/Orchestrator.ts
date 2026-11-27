/**
 * The orchestrator: the single authority over room state (JAM_SERVER.md). It validates who may do
 * what, applies queue and playback rules, owns the failover and expiry timers, and publishes
 * events to the gateway over the Bus. It never touches a socket.
 *
 * Every room mutation runs under that room's lock and is write-then-broadcast: the record is
 * saved to the StateStore before the events leave.
 */
import type { Bus, OutEvent, ToOrchestrator, VerifiedHello } from '../bus/Bus.ts';
import { TOPIC_GATEWAY, TOPIC_ORCHESTRATOR } from '../bus/Bus.ts';
import type { ParticipantRecord, RoomRecord, StateStore } from '../store/StateStore.ts';
import type { JamConfig } from '../config.ts';
import type {
  ClientMessage, ErrorCode, Limits, Playback, QueueItem, RoomState, Track, ReactionEmoji,
  CreateRoomResponse, ResolveJoinResponse, AddToQueueResponse, SkipResponse, TransferHostResponse, MetaResponse,
} from '../../../../protocol/jam/generated/jam-types.ts';
import { serverNow } from '../clock.ts';
import { BucketMap } from '../util/TokenBucket.ts';
import { KeyedLock } from '../util/KeyedLock.ts';
import { hashEquals, hashSecret, participantIdFor, randomId, randomSecret } from '../util/crypto.ts';
import { allowChannelId, allowImageUrl, cleanText } from './identity.ts';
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

const DJ_MESSAGE = "You're the DJ now";

/** A failed operation, mapped to an error event (WS) or an HTTP status (REST). */
export interface Failure {
  ok: false;
  code: ErrorCode;
  message: string;
  retryAfterMs?: number;
}

/** Success with a value. */
export interface Success<T> {
  ok: true;
  value: T;
}

/** Result of an orchestrator operation. */
export type Outcome<T> = Success<T> | Failure;

function fail(code: ErrorCode, message: string, retryAfterMs?: number): Failure {
  return retryAfterMs === undefined ? { ok: false, code, message } : { ok: false, code, message, retryAfterMs };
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

/** The authority half of the server. */
export class Orchestrator {
  private readonly Config: JamConfig;
  private readonly BusRef: Bus;
  private readonly Store: StateStore;
  private readonly Locks = new KeyedLock();
  private readonly GraceTimers = new Map<string, NodeJS.Timeout>();
  private readonly Reactions = new Map<string, ReactionWindow>();
  private readonly ReactionBuckets: BucketMap;
  private readonly ChatBuckets: BucketMap;
  private readonly QueueBuckets: BucketMap;
  private readonly PlayheadBuckets: BucketMap;
  private Sweeper: NodeJS.Timeout | null = null;
  private Unsubscribe: (() => void) | null = null;

  constructor(config: JamConfig, bus: Bus, store: StateStore) {
    this.Config = config;
    this.BusRef = bus;
    this.Store = store;
    this.ReactionBuckets = new BucketMap(config.reactionBucket);
    this.ChatBuckets = new BucketMap(config.chatBucket);
    this.QueueBuckets = new BucketMap(config.queueBucket);
    this.PlayheadBuckets = new BucketMap(config.playheadBucket);
  }

  /** Subscribes to the Bus and starts the idle sweeper. */
  Start(): void {
    this.Unsubscribe = this.BusRef.Subscribe(TOPIC_ORCHESTRATOR, (m) => this.OnMessage(m));
    this.Sweeper = setInterval(() => void this.SweepIdle(), this.Config.sweepIntervalMs);
    this.Sweeper.unref();
  }

  /** Stops timers and the subscription. */
  Stop(): void {
    this.Unsubscribe?.();
    if (this.Sweeper) clearInterval(this.Sweeper);
    for (const t of this.GraceTimers.values()) clearTimeout(t);
    for (const w of this.Reactions.values()) clearTimeout(w.timer);
    this.GraceTimers.clear();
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

  /** POST /v1/rooms (FR-01). */
  async CreateRoom(roomName: string | undefined): Promise<Outcome<CreateRoomResponse>> {
    if ((await this.Store.CountRooms()) >= this.Config.maxRooms) return fail('rate_limited', 'server is at room capacity');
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
      nextItem: 1,
      nextMessage: 1,
    };
    await this.Store.PutRoom(room);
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
    if (!room) return fail('not_found', 'no such room');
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
          this.Private(m.connId, { type: 'error', payload: { code: 'not_found', message: 'no such room', re_seq: m.reSeq } });
          this.Close(m.connId, CLOSE_ROOM_CLOSED, 'no such room');
        });
        return;
      case 'command':
        await this.InRoom(m.sessionId, (room) => this.Command(room, m.connId, m.participantId, m.message));
        return;
      case 'disconnect':
        await this.InRoom(m.sessionId, (room) => this.Disconnect(room, m.connId, m.participantId));
        return;
    }
  }

  /**
   * Loads the room under its lock, runs fn, saves the room unless fn deleted it.
   * Returns not_found (after onMissing) if the room doesn't exist.
   */
  private InRoom<T>(sessionId: string, fn: (room: RoomRecord) => Promise<Outcome<T>> | Outcome<T> | Promise<void> | void, onMissing?: () => void): Promise<Outcome<T>> {
    return this.Locks.Run(sessionId, async () => {
      const room = await this.Store.GetRoom(sessionId);
      if (!room) {
        onMissing?.();
        return fail('not_found', 'no such room');
      }
      const out = await fn(room);
      if (await this.Store.GetRoom(sessionId)) await this.Store.PutRoom(room);
      return (out ?? ok(undefined as T)) as Outcome<T>;
    });
  }

  private Broadcast(sessionId: string, event: OutEvent, exceptConnId?: string): void {
    this.BusRef.Publish(TOPIC_GATEWAY, exceptConnId === undefined ? { kind: 'broadcast', sessionId, event } : { kind: 'broadcast', sessionId, event, exceptConnId });
  }

  private Private(connId: string, event: OutEvent): void {
    this.BusRef.Publish(TOPIC_GATEWAY, { kind: 'private', connId, event });
  }

  private Close(connId: string, code: number, reason: string): void {
    this.BusRef.Publish(TOPIC_GATEWAY, { kind: 'close', connId, code, reason });
  }

  private Reject(connId: string, code: ErrorCode, message: string, reSeq: number, closeCode: number): void {
    this.Private(connId, { type: 'error', payload: { code, message, re_seq: reSeq } });
    this.Close(connId, closeCode, code);
  }

  // ---------------------------------------------------------------------------------------------
  // Join, leave, disconnect, failover
  // ---------------------------------------------------------------------------------------------

  private Join(room: RoomRecord, connId: string, hello: VerifiedHello, reSeq: number): void {
    if (!hashEquals(hashSecret(hello.joinToken), hashSecret(room.joinToken))) {
      this.Reject(connId, 'not_found', 'no such room', reSeq, CLOSE_ROOM_CLOSED);
      return;
    }
    if (room.denylist.includes(hello.publicKey)) {
      this.Reject(connId, 'denied', 'you were removed from this room', reSeq, CLOSE_KICKED);
      return;
    }
    const displayName = cleanText(hello.displayName, 64);
    if (displayName === '') {
      this.Reject(connId, 'bad_request', 'display name is empty', reSeq, CLOSE_HANDSHAKE_FAILED);
      return;
    }
    const pid = participantIdFor(room.sessionId, hello.publicKey);
    const existing = room.participants.find((p) => p.id === pid);
    if (!existing && room.participants.length >= this.Config.participantsMax) {
      this.Reject(connId, 'room_full', 'room is full', reSeq, CLOSE_HANDSHAKE_FAILED);
      return;
    }

    // Host seat: the creator claims it with the host_token on its first hello.
    let bClaim = false;
    if (hello.hostToken !== undefined) {
      if (!hashEquals(hashSecret(hello.hostToken), room.hostTokenHash)) {
        this.Reject(connId, 'unauthorized', 'bad host token', reSeq, CLOSE_HANDSHAKE_FAILED);
        return;
      }
      if (room.bHostClaimed && room.hostId !== pid) {
        this.Reject(connId, 'forbidden', 'host token is bound to another key', reSeq, CLOSE_HANDSHAKE_FAILED);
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
      this.Close(existing.connId, CLOSE_REPLACED, 'replaced by a newer connection');
      room.participants[room.participants.indexOf(existing)] = rec;
    } else {
      room.participants.push(rec);
    }
    room.lastActivityMs = now;

    // Becoming host: creator claim, a hostless room, or the host back within its grace period.
    let hostReason: 'claimed' | null = null;
    if (bClaim) {
      room.bHostClaimed = true;
      room.hostId = pid;
    } else if (room.bHostClaimed && room.hostId === null) {
      room.hostId = pid;
      hostReason = 'claimed';
    }
    if (room.hostId === pid) this.CancelGrace(room.sessionId);

    this.BusRef.Publish(TOPIC_GATEWAY, { kind: 'attach', connId, sessionId: room.sessionId, participantId: pid });
    this.Private(connId, {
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
    if (!existing) this.Broadcast(room.sessionId, { type: 'participant_joined', payload: { participant: this.PublicParticipant(rec) } }, connId);
    if (hostReason) {
      const token = this.RotateHostToken(room);
      this.Broadcast(room.sessionId, { type: 'host_changed', payload: { host_id: pid, previous_host_id: null, reason: 'claimed' } });
      this.Private(connId, { type: 'host_granted', payload: { host_token: token, reason: 'failover', message: DJ_MESSAGE } });
    }
    this.Private(connId, { type: 'state_snapshot', payload: { room: this.Snapshot(room) } });
    log('info', 'room.joined', { session: room.sessionId, pid, rejoin: existing !== undefined, participants: room.participants.length });
  }

  private Disconnect(room: RoomRecord, connId: string, pid: string): void {
    const p = room.participants.find((x) => x.id === pid);
    if (!p || p.connId !== connId) return; // replaced, kicked or left already
    this.RemoveParticipant(room, p, 'disconnected');
    if (room.hostId === pid) this.StartGrace(room.sessionId, pid);
  }

  private RemoveParticipant(room: RoomRecord, p: ParticipantRecord, reason: 'left' | 'disconnected' | 'kicked'): void {
    room.participants = room.participants.filter((x) => x !== p);
    const key = `${room.sessionId}:${p.id}`;
    this.ReactionBuckets.Delete(key);
    this.ChatBuckets.Delete(key);
    this.QueueBuckets.Delete(key);
    this.PlayheadBuckets.Delete(key);
    this.Broadcast(room.sessionId, { type: 'participant_left', payload: { participant_id: p.id, reason } });
  }

  private StartGrace(sessionId: string, hostId: string): void {
    this.CancelGrace(sessionId);
    const t = setTimeout(() => {
      this.GraceTimers.delete(sessionId);
      void this.InRoom(sessionId, (room) => {
        if (room.hostId !== hostId || room.participants.some((p) => p.id === hostId)) return;
        this.Failover(room, 'failover');
      });
    }, this.Config.failoverGraceMs);
    t.unref();
    this.GraceTimers.set(sessionId, t);
  }

  private CancelGrace(sessionId: string): void {
    const t = this.GraceTimers.get(sessionId);
    if (t) clearTimeout(t);
    this.GraceTimers.delete(sessionId);
  }

  /** FR-09: the earliest joiner still connected becomes host; nobody left means no host. */
  private Failover(room: RoomRecord, reason: 'failover' | 'host_left'): void {
    const previous = room.hostId;
    const next = [...room.participants].filter((p) => p.id !== previous).sort((a, b) => a.joinedAtMs - b.joinedAtMs)[0];
    room.hostId = next ? next.id : null;
    const token = this.RotateHostToken(room);
    this.Broadcast(room.sessionId, { type: 'host_changed', payload: { host_id: room.hostId, previous_host_id: previous, reason } });
    if (next) this.Private(next.connId, { type: 'host_granted', payload: { host_token: token, reason, message: DJ_MESSAGE } });
    log('info', 'room.host_failover', { session: room.sessionId, reason, has_host: next !== undefined });
  }

  private RotateHostToken(room: RoomRecord): string {
    const token = randomSecret();
    room.hostTokenHash = hashSecret(token);
    return token;
  }

  // ---------------------------------------------------------------------------------------------
  // Commands
  // ---------------------------------------------------------------------------------------------

  private Command(room: RoomRecord, connId: string, pid: string, message: ClientMessage): void {
    const p = room.participants.find((x) => x.id === pid);
    if (!p || p.connId !== connId) return; // stale connection
    const actor: Actor = { participantId: pid, connId };
    const reSeq = message.seq;
    let r: Outcome<unknown>;
    let bAck = true;
    switch (message.type) {
      case 'resync':
        this.Private(connId, { type: 'state_snapshot', payload: { room: this.Snapshot(room) } });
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
      case 'leave': this.Leave(room, p); return;
      case 'hello':
      case 'ping':
        return; // handled by the gateway
    }
    if (!r.ok) {
      const payload = { code: r.code, message: r.message, re_seq: reSeq } as { code: ErrorCode; message: string; re_seq: number; retry_after_ms?: number };
      if (r.retryAfterMs !== undefined) payload.retry_after_ms = r.retryAfterMs;
      this.Private(connId, { type: 'error', payload });
      return;
    }
    room.lastActivityMs = serverNow();
    if (bAck) this.Private(connId, { type: 'ack', payload: { re_seq: reSeq } });
  }

  private RequireHost(room: RoomRecord, actor: Actor): Failure | null {
    return room.hostId === actor.participantId ? null : fail('forbidden', 'host only');
  }

  private Limit(buckets: BucketMap, room: RoomRecord, actor: Actor, what: string): Failure | null {
    const wait = buckets.Take(`${room.sessionId}:${actor.participantId}`);
    return wait === 0 ? null : fail('rate_limited', `too many ${what}`, wait);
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
    this.Broadcast(room.sessionId, { type: 'state_delta', payload: { op: 'queue_add', item, index: room.queue.length - 1 } });
    return ok(item);
  }

  /** FR-05. */
  private QueueRemove(room: RoomRecord, actor: Actor, itemId: string): Outcome<null> {
    const denied = this.RequireHost(room, actor);
    if (denied) return denied;
    const i = room.queue.findIndex((q) => q.item_id === itemId);
    if (i < 0) return fail('not_found', 'no such queue item');
    room.queue.splice(i, 1);
    this.Broadcast(room.sessionId, { type: 'state_delta', payload: { op: 'queue_remove', item_id: itemId } });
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
    this.Broadcast(room.sessionId, { type: 'state_delta', payload: { op: 'queue_move', item_id: itemId, to_index: to } });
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
    this.Broadcast(room.sessionId, { type: 'state_delta', payload: { op: 'playback', playback: next } });
    return ok(null);
  }

  /** Moves the queue head to now playing, starting at `start`; an empty queue stops. */
  private Advance(room: RoomRecord, start: number): void {
    const head = room.queue.shift() ?? null;
    if (head) this.Broadcast(room.sessionId, { type: 'state_delta', payload: { op: 'queue_remove', item_id: head.item_id } });
    room.nowPlaying = head;
    room.playback = head
      ? { status: 'playing', item_id: head.item_id, pos_ms: 0, at_server_ms: start }
      : { status: 'stopped', item_id: null, pos_ms: 0, at_server_ms: serverNow() };
    this.Broadcast(room.sessionId, { type: 'state_delta', payload: { op: 'now_playing', now_playing: head, playback: room.playback } });
  }

  /** Host pulse (FR-06), fanned out to everyone but the host. */
  private Playhead(room: RoomRecord, actor: Actor, ph: { item_id: string; pos_ms: number; sampled_at_server_ms: number; playing: boolean }): Outcome<null> {
    const denied = this.RequireHost(room, actor);
    if (denied) return denied;
    const limited = this.Limit(this.PlayheadBuckets, room, actor, 'playhead pulses');
    if (limited) return limited;
    if (room.nowPlaying?.item_id !== ph.item_id) return ok(null); // stale pulse from before a skip
    const received = serverNow();
    void this.Store.SetPlayhead(room.sessionId, { itemId: ph.item_id, posMs: ph.pos_ms, sampledAtServerMs: ph.sampled_at_server_ms, receivedMs: received, bPlaying: ph.playing });
    this.Broadcast(
      room.sessionId,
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
      const timer = setTimeout(() => void this.Locks.Run(sessionId, async () => this.FlushReactions(sessionId)), this.Config.reactionWindowMs);
      timer.unref();
      w = { timer, counts: new Map() };
      this.Reactions.set(sessionId, w);
    }
    const e = w.counts.get(emoji) ?? { count: 0, from: new Set<string>() };
    e.count++;
    if (e.from.size < 10) e.from.add(actor.participantId);
    w.counts.set(emoji, e);
    return ok(null);
  }

  private FlushReactions(sessionId: string): void {
    const w = this.Reactions.get(sessionId);
    this.Reactions.delete(sessionId);
    if (!w || w.counts.size === 0) return;
    const reactions = [...w.counts.entries()].map(([emoji, v]) => ({ emoji: emoji as ReactionEmoji, count: v.count, from: [...v.from] }));
    this.Broadcast(sessionId, { type: 'reaction_burst', payload: { window_ms: this.Config.reactionWindowMs, reactions } });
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
    this.Broadcast(room.sessionId, { type: 'chat_message', payload: { message } });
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
    this.Broadcast(room.sessionId, { type: 'host_changed', payload: { host_id: to, previous_host_id: previous, reason: 'transfer' } });
    this.Private(target.connId, { type: 'host_granted', payload: { host_token: token, reason: 'transfer', message: DJ_MESSAGE } });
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
    this.RemoveParticipant(room, p, 'kicked');
    this.Reject(p.connId, 'denied', 'you were removed from this room', 0, CLOSE_KICKED);
    log('info', 'room.kicked', { session: room.sessionId, pid: p.id });
    return ok(null);
  }

  private RotateJoinToken(room: RoomRecord, actor: Actor): Outcome<null> {
    const denied = this.RequireHost(room, actor);
    if (denied) return denied;
    room.joinToken = randomId();
    if (actor.connId) this.Private(actor.connId, { type: 'join_token_rotated', payload: { join_token: room.joinToken } });
    return ok(null);
  }

  /** FR-12: others are unaffected; a leaving host hands over at once. */
  private Leave(room: RoomRecord, p: ParticipantRecord): void {
    this.RemoveParticipant(room, p, 'left');
    room.lastActivityMs = serverNow();
    if (room.hostId === p.id) {
      this.CancelGrace(room.sessionId);
      this.Failover(room, 'host_left');
    }
    this.Close(p.connId, CLOSE_NORMAL, 'left');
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

  /** FR-10: closes rooms idle for longer than the TTL. */
  async SweepIdle(): Promise<number> {
    let closed = 0;
    const cutoff = serverNow() - this.Config.idleTtlMs;
    for (const id of await this.Store.ListRoomIds()) {
      await this.Locks.Run(id, async () => {
        const room = await this.Store.GetRoom(id);
        if (!room || room.lastActivityMs > cutoff) return;
        this.Broadcast(id, { type: 'room_closed', payload: { reason: 'expired' } });
        this.BusRef.Publish(TOPIC_GATEWAY, { kind: 'close_room', sessionId: id, code: CLOSE_ROOM_CLOSED, reason: 'room expired' });
        this.CancelGrace(id);
        const w = this.Reactions.get(id);
        if (w) clearTimeout(w.timer);
        this.Reactions.delete(id);
        await this.Store.DeleteRoom(id);
        closed++;
        log('info', 'room.expired', { session: id });
      });
    }
    return closed;
  }
}
