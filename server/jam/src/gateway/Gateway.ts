/**
 * The gateway: sockets, the handshake, per-room seq and fan-out (JAM_SERVER.md). It holds no
 * room state beyond who is attached where; every decision is the orchestrator's.
 *
 * Per connection: challenge → hello (Ed25519 over the nonce, verified here) → join request on the
 * Bus → attach (from the orchestrator) → commands. Pings are answered here for the lowest latency
 * (10.5).
 */
import type { IncomingMessage } from 'node:http';
import type { Duplex } from 'node:stream';
import { WebSocketServer, type WebSocket, type RawData } from 'ws';
import type { Bus, OutEvent, ToGateway } from '../bus/Bus.ts';
import { TOPIC_GATEWAY, TOPIC_ORCHESTRATOR, VOLATILE_EVENTS } from '../bus/Bus.ts';
import type { JamConfig } from '../config.ts';
import { Protocol, PROTOCOL_VERSION } from '../protocol/Protocol.ts';
import { serverNow, monoNow, wallNow } from '../clock.ts';
import { TokenBucket } from '../util/TokenBucket.ts';
import { helloSigningInput, randomSecret, verifyEd25519 } from '../util/crypto.ts';
import { log } from '../util/log.ts';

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
  slowReader: 4009,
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
  participantId: string | null;
  frames: TokenBucket;
  pings: TokenBucket;
  bAlive: boolean;
  /** close() was called; frames are ignored from here on. */
  bClosing: boolean;
  handshakeTimer: NodeJS.Timeout | null;
}

/** Sockets half of the server. */
export class Gateway {
  private readonly Config: JamConfig;
  private readonly BusRef: Bus;
  private readonly Proto: Protocol;
  private readonly Wss: WebSocketServer;
  private readonly Conns = new Map<string, Conn>();
  private readonly Rooms = new Map<string, Set<Conn>>();
  private readonly Seq = new Map<string, number>();
  private readonly PerIp = new Map<string, number>();
  private Heartbeat: NodeJS.Timeout | null = null;
  private Unsubscribe: (() => void) | null = null;
  private NextConn = 1;
  /** Outgoing frames that failed schema validation (validateOutgoing); tests assert zero. */
  OutgoingViolations = 0;

  constructor(config: JamConfig, bus: Bus, protocol: Protocol) {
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
    for (const c of this.Conns.values()) c.ws.terminate();
    this.Conns.clear();
    this.Rooms.clear();
    this.Wss.close();
  }

  /** Number of open sockets (tests, /meta later). */
  ConnectionCount(): number {
    return this.Conns.size;
  }

  /**
   * Upgrades an HTTP request that the router already matched to /v1/rooms/{id}/ws and whose
   * Origin it already checked.
   */
  HandleUpgrade(req: IncomingMessage, socket: Duplex, head: Buffer, sessionId: string, ip: string): void {
    const perIp = this.PerIp.get(ip) ?? 0;
    if (perIp >= this.Config.maxConnectionsPerIp || this.Conns.size >= this.Config.maxConnectionsTotal) {
      socket.end('HTTP/1.1 429 Too Many Requests\r\nConnection: close\r\nContent-Length: 0\r\n\r\n');
      return;
    }
    this.Wss.handleUpgrade(req, socket, head, (ws) => this.OnConnection(ws, sessionId, ip));
  }

  private OnConnection(ws: WebSocket, sessionId: string, ip: string): void {
    const c: Conn = {
      id: `c${this.NextConn++}`,
      ws,
      ip,
      sessionId,
      phase: 'handshake',
      nonce: randomSecret(),
      participantId: null,
      frames: new TokenBucket(this.Config.frameBucket[0], this.Config.frameBucket[1]),
      pings: new TokenBucket(this.Config.pingBucket[0], this.Config.pingBucket[1]),
      bAlive: true,
      bClosing: false,
      handshakeTimer: null,
    };
    this.Conns.set(c.id, c);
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
      const hello: { joinToken: string; publicKey: string; displayName: string; avatarUrl?: string; channelId?: string; hostToken?: string } = {
        joinToken: h.join_token,
        publicKey: h.public_key,
        displayName: h.display_name,
      };
      if (h.avatar_url !== undefined) hello.avatarUrl = h.avatar_url;
      if (h.channel_id !== undefined) hello.channelId = h.channel_id;
      if (h.host_token !== undefined) hello.hostToken = h.host_token;
      this.BusRef.Publish(TOPIC_ORCHESTRATOR, { kind: 'join', connId: c.id, sessionId: c.sessionId, hello, reSeq: msg.seq });
      return;
    }

    if (c.phase === 'joining') return; // the client must wait for welcome; extra frames are dropped

    if (msg.type === 'hello') {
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
    this.BusRef.Publish(TOPIC_ORCHESTRATOR, { kind: 'command', connId: c.id, sessionId: c.sessionId, participantId: c.participantId!, message: msg });
  }

  private OnClose(c: Conn): void {
    const wasJoined = c.phase === 'attached' || c.phase === 'joining';
    c.phase = 'closed';
    if (c.handshakeTimer) clearTimeout(c.handshakeTimer);
    if (!this.Conns.delete(c.id)) return;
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
  }

  private CloseConn(c: Conn, code: number, reason: string): void {
    if (c.bClosing || c.phase === 'closed') return;
    c.bClosing = true;
    c.ws.close(code, reason);
    // A peer that never answers the close handshake is cut after a short wait.
    setTimeout(() => c.ws.terminate(), 2000).unref();
  }

  private OnBus(m: ToGateway): void {
    switch (m.kind) {
      case 'attach': {
        const c = this.Conns.get(m.connId);
        if (!c || c.phase !== 'joining') return;
        c.phase = 'attached';
        c.participantId = m.participantId;
        if (c.handshakeTimer) clearTimeout(c.handshakeTimer);
        let set = this.Rooms.get(m.sessionId);
        if (!set) this.Rooms.set(m.sessionId, (set = new Set()));
        set.add(c);
        return;
      }
      case 'broadcast': {
        let seq = this.Seq.get(m.sessionId) ?? 0;
        if (!VOLATILE_EVENTS.has(m.event.type)) this.Seq.set(m.sessionId, ++seq);
        const frame = this.Frame(m.event, seq);
        for (const c of this.Rooms.get(m.sessionId) ?? []) {
          if (c.id !== m.exceptConnId) this.SendRaw(c, frame);
        }
        return;
      }
      case 'private': {
        const c = this.Conns.get(m.connId);
        if (c) this.SendPrivate(c, m.event);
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
