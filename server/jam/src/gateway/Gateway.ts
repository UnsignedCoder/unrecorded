/**
 * The gateway: sockets, the handshake and fan-out (JAM_SERVER.md). It holds no room state beyond
 * who is attached where; every decision is the orchestrator's, including each frame's seq
 * (ADR-0090).
 *
 * Per connection: challenge → (server_auth → server_proof, ADR-0190) → hello (Ed25519 over the
 * nonce, verified here) → flags check → room
 * subscription → join request on the Bus → attach (from the orchestrator) → commands. Pings are
 * answered here for the lowest latency (10.5).
 */
import type { IncomingMessage } from 'node:http';
import type { Duplex } from 'node:stream';
import { WebSocketServer, type WebSocket, type RawData } from 'ws';
import type { Bus, OutEvent, ToGateway, VerifiedHello } from '../bus/Bus.ts';
import { TOPIC_GATEWAY, TOPIC_ORCHESTRATOR, VOLATILE_EVENTS } from '../bus/Bus.ts';
import type { JamConfig } from '../config.ts';
import { Protocol, PROTOCOL_VERSION } from '../protocol/Protocol.ts';
import { serverNow, monoNow, wallNow } from '../clock.ts';
import { TokenBucket } from '../util/TokenBucket.ts';
import { hashSecret, helloSigningInput, randomSecret, verifyEd25519 } from '../util/crypto.ts';
import { log } from '../util/log.ts';
import type { JamMetrics } from '../metrics/Metrics.ts';
import type { Flags } from '../flags/Flags.ts';

/** Close codes (JAM_PROTOCOL.md). */
export const CLOSE = {
  normal: 1000,
  goingAway: 1001,
  handshakeTimeout: 4000,
  handshakeFailed: 4001,
  protocolViolation: 4002,
  kicked: 4003,
  roomClosed: 4004,
  replaced: 4005,
  flood: 4008,
  // No code for a slow reader: its socket is terminated (the client sees 1006), because a close
  // frame would queue behind the very backlog that tripped the cap (ADR-0238, JAM_PROTOCOL.md).
} as const;

type Phase = 'handshake' | 'joining' | 'attached' | 'closed';

/** One socket. */
interface Conn {
  id: string;
  ws: WebSocket;
  ip: string;
  sessionId: string;
  phase: Phase;
  nonce: string | null;
  /** server_auth was answered on this connection (at most once). */
  bProved: boolean;
  participantId: string | null;
  frames: TokenBucket;
  pings: TokenBucket;
  bAlive: boolean;
  /** close() was called; frames are ignored from here on. */
  bClosing: boolean;
  handshakeTimer: NodeJS.Timeout | null;
  /** Server time the socket opened, and when the signed hello arrived (metrics). */
  openedAtMs: number;
  helloAtMs: number;
  /** The verified hello without the host token, kept for a roll call after a lost shard (11.4.3). */
  hello: VerifiedHello | null;
  /** SHA-256 of the join token that hello presented (roll call, M10-46); never the token itself. */
  joinTokenHash: string | null;
  attachedAtMs: number;
  /** This connection holds a room-watch reference. */
  bWatching: boolean;
}

/** Optional collaborators of a gateway. */
export interface GatewayDeps {
  /** Instance id; prefixes every connection id so ids are unique across gateways. */
  instanceId?: string;
  metrics?: JamMetrics;
  flags?: Flags;
}

/** Sockets half of the server. */
export class Gateway {
  /** Prefix of every connection id. */
  readonly InstanceId: string;
  private readonly Config: JamConfig;
  private readonly BusRef: Bus;
  private readonly Proto: Protocol;
  private readonly Metrics: JamMetrics | null;
  private readonly FlagsRef: Flags | null;
  private readonly Wss: WebSocketServer;
  private readonly Conns = new Map<string, Conn>();
  private readonly Rooms = new Map<string, Set<Conn>>();
  /** Latest seq seen per room, for the frames the gateway writes itself (challenge, pong). */
  private readonly Seq = new Map<string, number>();
  private readonly PerIp = new Map<string, number>();
  /** Connections per room holding a watch; the Bus subscription lives while this is above 0. */
  private readonly Watchers = new Map<string, number>();
  private readonly Watching = new Map<string, Promise<void>>();
  private Heartbeat: NodeJS.Timeout | null = null;
  private Unsubscribe: (() => void) | null = null;
  private NextConn = 1;
  private bDraining = false;
  /** Outgoing frames that failed schema validation (validateOutgoing); tests assert zero. */
  OutgoingViolations = 0;

  constructor(config: JamConfig, bus: Bus, protocol: Protocol, deps: GatewayDeps = {}) {
    this.InstanceId = deps.instanceId ?? 'gw';
    this.Metrics = deps.metrics ?? null;
    this.FlagsRef = deps.flags ?? null;
    this.Config = config;
    this.BusRef = bus;
    this.Proto = protocol;
    // perMessageDeflate off: no decompression bombs, no compression side channels (M10-05).
    // ws 8.23 options @types/ws doesn't know yet are passed through the cast.
    const options = {
      noServer: true,
      clientTracking: false,
      perMessageDeflate: false,
      maxPayload: config.maxMessageBytes,
      autoPong: true,
      maxPendingAutoPongs: 8,
      maxFragments: 64,
      skipUTF8Validation: false,
      allowSynchronousEvents: false,
    };
    this.Wss = new WebSocketServer(options as ConstructorParameters<typeof WebSocketServer>[0]);
  }

  /** Subscribes to the Bus and starts the heartbeat. */
  Start(): void {
    this.Unsubscribe = this.BusRef.Subscribe(TOPIC_GATEWAY, (m) => this.OnBus(m));
    this.Heartbeat = setInterval(() => this.Beat(), this.Config.heartbeatIntervalMs);
    this.Heartbeat.unref();
  }

  /** Closes every socket and stops. */
  Stop(): void {
    this.Unsubscribe?.();
    if (this.Heartbeat) clearInterval(this.Heartbeat);
    for (const c of this.Conns.values()) {
      // Tell the orchestrator, so a clean stop never waits for the reaper.
      if (c.phase === 'attached' && c.participantId) this.BusRef.Publish(TOPIC_ORCHESTRATOR, { kind: 'disconnect', connId: c.id, sessionId: c.sessionId, participantId: c.participantId });
      c.ws.terminate();
    }
    this.Conns.clear();
    this.Rooms.clear();
    this.Wss.close();
  }

  /** Number of open sockets (tests, metrics). */
  ConnectionCount(): number {
    return this.Conns.size;
  }

  /** True while draining for a deploy: /healthz reports 503 and upgrades are refused. */
  IsDraining(): boolean {
    return this.bDraining;
  }

  /**
   * Connection draining (11.5): refuse new upgrades, then close every socket with 1001 spread
   * evenly over windowMs, so clients reconnect (through the load balancer, to another gateway) in
   * a trickle instead of a stampede. Resolves when every socket is gone.
   */
  async Drain(windowMs: number): Promise<void> {
    this.bDraining = true;
    const conns = [...this.Conns.values()];
    const step = conns.length > 0 ? windowMs / conns.length : 0;
    conns.forEach((c, i) => {
      setTimeout(() => {
        this.Metrics?.Drains.inc();
        this.CloseConn(c, CLOSE.goingAway, 'server draining');
      }, Math.floor(i * step)).unref();
    });
    const deadline = Date.now() + windowMs + 5000;
    while (this.Conns.size > 0 && Date.now() < deadline) await new Promise((r) => setTimeout(r, 50));
  }

  /**
   * Upgrades an HTTP request that the router already matched to /v1/rooms/{id}/ws and whose
   * Origin it already checked.
   */
  HandleUpgrade(req: IncomingMessage, socket: Duplex, head: Buffer, sessionId: string, ip: string): void {
    if (this.bDraining) {
      this.Metrics?.WsConnects.inc({ result: 'draining' });
      socket.end('HTTP/1.1 503 Service Unavailable\r\nConnection: close\r\nRetry-After: 1\r\nContent-Length: 0\r\n\r\n');
      return;
    }
    const perIp = this.PerIp.get(ip) ?? 0;
    if (perIp >= this.Config.maxConnectionsPerIp || this.Conns.size >= this.Config.maxConnectionsTotal) {
      this.Metrics?.WsConnects.inc({ result: 'capacity' });
      socket.end('HTTP/1.1 429 Too Many Requests\r\nConnection: close\r\nContent-Length: 0\r\n\r\n');
      return;
    }
    this.Metrics?.WsConnects.inc({ result: 'accepted' });
    this.Wss.handleUpgrade(req, socket, head, (ws) => this.OnConnection(ws, sessionId, ip));
  }

  private OnConnection(ws: WebSocket, sessionId: string, ip: string): void {
    const c: Conn = {
      id: `${this.InstanceId}.${this.NextConn++}`,
      ws,
      ip,
      sessionId,
      phase: 'handshake',
      nonce: randomSecret(),
      bProved: false,
      participantId: null,
      frames: new TokenBucket(this.Config.frameBucket[0], this.Config.frameBucket[1]),
      pings: new TokenBucket(this.Config.pingBucket[0], this.Config.pingBucket[1]),
      bAlive: true,
      bClosing: false,
      handshakeTimer: null,
      openedAtMs: serverNow(),
      helloAtMs: 0,
      hello: null,
      joinTokenHash: null,
      attachedAtMs: 0,
      bWatching: false,
    };
    this.Conns.set(c.id, c);
    this.Metrics?.WsConnections.set(this.Conns.size);
    this.PerIp.set(ip, (this.PerIp.get(ip) ?? 0) + 1);
    c.handshakeTimer = setTimeout(() => {
      if (c.phase === 'handshake' || c.phase === 'joining') this.CloseConn(c, CLOSE.handshakeTimeout, 'handshake timeout');
    }, this.Config.handshakeTimeoutMs);
    c.handshakeTimer.unref();

    ws.on('pong', () => (c.bAlive = true));
    ws.on('message', (data, isBinary) => this.OnFrame(c, data, isBinary));
    ws.on('close', () => this.OnClose(c));
    ws.on('error', () => ws.terminate());

    this.SendPrivate(c, { type: 'challenge', payload: { nonce: c.nonce!, protocol: PROTOCOL_VERSION, server_time_ms: serverNow() } });
  }

  private OnFrame(c: Conn, data: RawData, isBinary: boolean): void {
    if (c.phase === 'closed' || c.bClosing) return;
    if (c.frames.Take() !== 0) {
      this.CloseConn(c, CLOSE.flood, 'too many frames');
      return;
    }
    if (isBinary) {
      this.CloseConn(c, CLOSE.protocolViolation, 'binary frames are not part of the protocol');
      return;
    }
    const text = Array.isArray(data) ? Buffer.concat(data).toString('utf8') : Buffer.from(data as ArrayBuffer).toString('utf8');
    const parsed = this.Proto.ParseClientFrame(text);
    this.Metrics?.FramesIn.inc({ type: parsed.ok ? parsed.message.type : 'invalid' });
    if (!parsed.ok) {
      if (c.phase !== 'attached') {
        this.CloseConn(c, CLOSE.handshakeFailed, 'invalid hello');
        return;
      }
      const payload: { code: 'bad_request'; message: string; re_seq?: number } = { code: 'bad_request', message: parsed.error.slice(0, 200) };
      if (parsed.seq !== undefined) payload.re_seq = parsed.seq;
      this.SendPrivate(c, { type: 'error', payload });
      return;
    }
    const msg = parsed.message;

    if (c.phase === 'handshake') {
      // ADR-0190: the client may first ask the server to prove its identity key, once. Without a
      // key the server behaves like one from before server_auth: the frame isn't a hello, so 4001.
      if (msg.type === 'server_auth' && !c.bProved && this.Config.serverIdentity) {
        c.bProved = true;
        this.SendPrivate(c, { type: 'server_proof', payload: this.Config.serverIdentity.Prove('ws', c.sessionId, msg.payload.nonce) });
        return;
      }
      if (msg.type !== 'hello') {
        this.CloseConn(c, CLOSE.handshakeFailed, 'hello expected');
        return;
      }
      const h = msg.payload;
      if (h.protocol !== PROTOCOL_VERSION) {
        this.SendPrivate(c, { type: 'error', payload: { code: 'unsupported_protocol', message: `this server speaks protocol ${PROTOCOL_VERSION}`, re_seq: msg.seq } });
        this.CloseConn(c, CLOSE.handshakeFailed, 'unsupported protocol');
        return;
      }
      const nonce = c.nonce;
      c.nonce = null; // single use, whatever happens next
      if (!nonce || !verifyEd25519(h.public_key, h.signature, helloSigningInput(c.sessionId, nonce, h.public_key))) {
        this.SendPrivate(c, { type: 'error', payload: { code: 'handshake_failed', message: 'bad signature', re_seq: msg.seq } });
        this.CloseConn(c, CLOSE.handshakeFailed, 'bad signature');
        return;
      }
      c.phase = 'joining';
      c.helloAtMs = serverNow();
      const hello: VerifiedHello = { joinToken: h.join_token, publicKey: h.public_key, displayName: h.display_name };
      if (h.avatar_url !== undefined) hello.avatarUrl = h.avatar_url;
      if (h.channel_id !== undefined) hello.channelId = h.channel_id;
      // The roll-call copy never holds the host token or the join token.
      c.hello = { ...hello, joinToken: '' };
      c.joinTokenHash = hashSecret(h.join_token);
      if (h.host_token !== undefined) hello.hostToken = h.host_token;
      void this.AfterHello(c, hello, msg.seq);
      return;
    }

    if (c.phase === 'joining') return; // the client must wait for welcome; extra frames are dropped

    if (msg.type === 'hello' || msg.type === 'server_auth') {
      this.SendPrivate(c, { type: 'error', payload: { code: 'bad_request', message: 'already joined', re_seq: msg.seq } });
      return;
    }
    if (msg.type === 'ping') {
      const wait = c.pings.Take();
      if (wait !== 0) {
        this.SendPrivate(c, { type: 'error', payload: { code: 'rate_limited', message: 'too many pings', re_seq: msg.seq, retry_after_ms: wait } });
        return;
      }
      this.SendPrivate(c, {
        type: 'pong',
        payload: { ping_id: msg.payload.ping_id, client_ts: msg.payload.client_ts, server_time_ms: serverNow(), server_wall_ms: wallNow(), server_mono_ms: monoNow() },
      });
      return;
    }
    this.BusRef.Publish(TOPIC_ORCHESTRATOR, { kind: 'command', connId: c.id, sessionId: c.sessionId, participantId: c.participantId!, message: msg, receivedAtMs: serverNow() });
  }

  /** Flags (11.7.1), then the room subscription, then the join: in that order, so no answer is lost. */
  private async AfterHello(c: Conn, hello: VerifiedHello, reSeq: number): Promise<void> {
    if (this.FlagsRef) {
      const f = await this.FlagsRef.Check();
      if (!f.ok) {
        this.Metrics?.FlagRefusals.inc({ where: 'handshake' });
        this.SendPrivate(c, { type: 'error', payload: { code: 'rate_limited', message: 'the Jam is switched off here for now', re_seq: reSeq, retry_after_ms: 60000 } });
        this.CloseConn(c, CLOSE.handshakeFailed, 'jam disabled');
        return;
      }
    }
    if (this.BusRef.WatchRoom) {
      try {
        await this.Watch(c);
      } catch {
        this.SendPrivate(c, { type: 'error', payload: { code: 'internal', message: 'try again', re_seq: reSeq, retry_after_ms: 1000 } });
        this.CloseConn(c, CLOSE.handshakeFailed, 'bus unavailable');
        return;
      }
    }
    if (c.phase !== 'joining' || c.bClosing) return;
    this.BusRef.Publish(TOPIC_ORCHESTRATOR, { kind: 'join', connId: c.id, sessionId: c.sessionId, hello, reSeq });
  }

  /** Takes a watch reference on the connection's room; the first one subscribes. */
  private Watch(c: Conn): Promise<void> {
    c.bWatching = true;
    const n = (this.Watchers.get(c.sessionId) ?? 0) + 1;
    this.Watchers.set(c.sessionId, n);
    let p = this.Watching.get(c.sessionId);
    if (!p) {
      p = this.BusRef.WatchRoom!(c.sessionId);
      this.Watching.set(c.sessionId, p);
      p.catch(() => {
        if (this.Watching.get(c.sessionId) === p) this.Watching.delete(c.sessionId);
      });
    }
    return p;
  }

  private Unwatch(c: Conn): void {
    if (!c.bWatching) return;
    c.bWatching = false;
    const n = (this.Watchers.get(c.sessionId) ?? 1) - 1;
    if (n > 0) {
      this.Watchers.set(c.sessionId, n);
      return;
    }
    this.Watchers.delete(c.sessionId);
    this.Watching.delete(c.sessionId);
    this.Seq.delete(c.sessionId);
    this.BusRef.UnwatchRoom?.(c.sessionId);
  }

  private OnClose(c: Conn): void {
    const wasJoined = c.phase === 'attached' || c.phase === 'joining';
    c.phase = 'closed';
    if (c.handshakeTimer) clearTimeout(c.handshakeTimer);
    if (!this.Conns.delete(c.id)) return;
    this.Metrics?.WsConnections.set(this.Conns.size);
    const n = (this.PerIp.get(c.ip) ?? 1) - 1;
    if (n <= 0) this.PerIp.delete(c.ip);
    else this.PerIp.set(c.ip, n);
    const room = this.Rooms.get(c.sessionId);
    if (room) {
      room.delete(c);
      if (room.size === 0) this.Rooms.delete(c.sessionId);
    }
    if (wasJoined && c.participantId) {
      this.BusRef.Publish(TOPIC_ORCHESTRATOR, { kind: 'disconnect', connId: c.id, sessionId: c.sessionId, participantId: c.participantId });
    }
    this.Unwatch(c);
  }

  private CloseConn(c: Conn, code: number, reason: string): void {
    if (c.bClosing || c.phase === 'closed') return;
    c.bClosing = true;
    this.Metrics?.WsCloses.inc({ code: String(code) });
    c.ws.close(code, reason);
    // A peer that never answers the close handshake is cut after a short wait.
    setTimeout(() => c.ws.terminate(), 2000).unref();
  }

  private NoteSeq(sessionId: string, seq: number | undefined): void {
    if (seq !== undefined && seq > (this.Seq.get(sessionId) ?? 0)) this.Seq.set(sessionId, seq);
  }

  private OnBus(m: ToGateway): void {
    switch (m.kind) {
      case 'attach': {
        const c = this.Conns.get(m.connId);
        if (!c || c.phase !== 'joining') return;
        c.phase = 'attached';
        c.participantId = m.participantId;
        c.attachedAtMs = serverNow();
        if (c.handshakeTimer) clearTimeout(c.handshakeTimer);
        this.Metrics?.HandshakeSeconds.observe((c.attachedAtMs - c.openedAtMs) / 1000);
        let set = this.Rooms.get(m.sessionId);
        if (!set) this.Rooms.set(m.sessionId, (set = new Set()));
        set.add(c);
        return;
      }
      case 'broadcast': {
        // The orchestrator owns seq (ADR-0090); the gateway remembers it for its own frames.
        this.NoteSeq(m.sessionId, m.seq);
        const set = this.Rooms.get(m.sessionId);
        if (!set) return;
        const frame = this.Frame(m.event, m.seq);
        let sent = 0;
        for (const c of set) {
          if (c.id === m.exceptConnId) continue;
          this.SendRaw(c, frame);
          sent++;
        }
        if (this.Metrics) {
          const kind = VOLATILE_EVENTS.has(m.event.type) ? 'volatile' : 'state';
          this.Metrics.FramesOut.inc({ kind }, sent);
          if (m.sentAtMs !== undefined) this.Metrics.FanoutSeconds.observe({ kind }, Math.max(0, serverNow() - m.sentAtMs) / 1000);
        }
        return;
      }
      case 'private': {
        const c = this.Conns.get(m.connId);
        if (!c) return;
        this.NoteSeq(c.sessionId, m.seq);
        this.SendRaw(c, this.Frame(m.event, m.seq ?? this.Seq.get(c.sessionId) ?? 0));
        this.Metrics?.FramesOut.inc({ kind: 'private' });
        if (m.event.type === 'state_snapshot' && c.helloAtMs > 0) {
          this.Metrics?.SnapshotSeconds.observe((serverNow() - c.helloAtMs) / 1000);
          c.helloAtMs = 0;
        }
        return;
      }
      case 'close': {
        const c = this.Conns.get(m.connId);
        if (c) this.CloseConn(c, m.code, m.reason);
        return;
      }
      case 'close_room': {
        for (const c of [...(this.Rooms.get(m.sessionId) ?? [])]) this.CloseConn(c, m.code, m.reason);
        for (const c of this.Conns.values()) if (c.sessionId === m.sessionId && c.phase !== 'attached') this.CloseConn(c, m.code, m.reason);
        this.Seq.delete(m.sessionId);
        return;
      }
      case 'rollcall': {
        const members = [...(this.Rooms.get(m.sessionId) ?? [])]
          .filter((c) => c.hello !== null && c.participantId !== null && !c.bClosing)
          .map((c) => ({ connId: c.id, participantId: c.participantId!, hello: c.hello!, ...(c.joinTokenHash ? { joinTokenHash: c.joinTokenHash } : {}), attachedAtMs: c.attachedAtMs }));
        if (members.length === 0) return;
        this.BusRef.Publish(TOPIC_ORCHESTRATOR, {
          kind: 'rollcall_reply', sessionId: m.sessionId, requestId: m.requestId, replyTo: m.replyTo, gatewayId: this.InstanceId, seq: this.Seq.get(m.sessionId) ?? 0, members,
        });
        return;
      }
      default: {
        // Compile time: a new ToGateway kind fails here until it is handled. Run time: a newer
        // orchestrator in a rolling upgrade can still send one, so it is logged and dropped.
        const unknown: never = m;
        log('warn', 'gateway.unknown_bus_message', { kind: String((unknown as { kind?: unknown }).kind).slice(0, 32) });
        return;
      }
    }
  }

  private Frame(event: OutEvent, seq: number): string {
    const frame = { type: event.type, seq, ts: serverNow(), payload: event.payload };
    if (this.Config.validateOutgoing) {
      const r = this.Proto.ValidateServerMessage(frame);
      if (!r.ok) {
        this.OutgoingViolations++;
        log('error', 'gateway.invalid_outgoing', { type: event.type, err: r.error });
      }
    }
    return JSON.stringify(frame);
  }

  private SendPrivate(c: Conn, event: OutEvent): void {
    this.SendRaw(c, this.Frame(event, this.Seq.get(c.sessionId) ?? 0));
  }

  private SendRaw(c: Conn, frame: string): void {
    if (c.ws.readyState !== c.ws.OPEN) return;
    if (c.ws.bufferedAmount > this.Config.maxBufferedBytes) {
      log('warn', 'gateway.slow_reader', { conn: c.id });
      this.Metrics?.SlowReaders.inc();
      c.ws.terminate();
      return;
    }
    c.ws.send(frame);
  }

  private Beat(): void {
    for (const c of this.Conns.values()) {
      if (!c.bAlive) {
        c.ws.terminate();
        continue;
      }
      c.bAlive = false;
      try {
        c.ws.ping();
      } catch {
        c.ws.terminate();
      }
    }
  }
}
