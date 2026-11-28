/**
 * Unrecorded Connect (plan 10.10, ADR-0200, docs/jam/CONNECT.md): the sockets on /v1/connect/ws.
 *
 * A Connect group is one listener's own devices. The server is a blind relay with a pairing desk:
 * - **Membership** is possession of the group token (derived on the devices from the group secret;
 *   the server keeps only its SHA-256, the group id) plus a verified Ed25519 device key (the same
 *   per-install key as the Jam). Nothing is stored on disk; a group exists while someone is in it,
 *   and its denylist is remembered in memory for connectRetireTtlMs after that.
 * - **Relay**: devices exchange sealed boxes (AES-256-GCM under a key the server never sees).
 *   The server stamps the sender's device id and routes to one device or to all. It never learns
 *   names, tracks, the queue or the volume.
 * - **Pairing**: a member asks for a one-time code (pair_start); a new device redeems it
 *   (pair_hello, rate limited per IP and server-wide, code burned on first use) and the two run a
 *   committed X25519 exchange through the server (pair_request / pair_key / pair_reveal); the
 *   member's user compares a 6-digit check code and approves (pair_grant: the group secret sealed
 *   with the pairing key). The server relays those keys and boxes; with the commitment and the
 *   check code it can't sit in the middle.
 *
 * Connect is in-process state, so it runs in the single-process server only (the split topology
 * hashes on the URL path, which carries no group id: see CONNECT.md, "Limits").
 */
import type { IncomingMessage } from 'node:http';
import type { Duplex } from 'node:stream';
import { WebSocketServer, type WebSocket, type RawData } from 'ws';
import type { JamConfig } from '../config.ts';
import type { Protocol } from '../protocol/Protocol.ts';
import { serverNow } from '../clock.ts';
import { BucketMap, TokenBucket } from '../util/TokenBucket.ts';
import { connectDeviceIdFor, connectGroupIdFor, connectHelloSigningInput, hashSecret, randomId, randomPairCode, randomSecret, verifyEd25519 } from '../util/crypto.ts';
import { log } from '../util/log.ts';
import type { ConnectClientMessage, ConnectServerEventMap, ConnectServerEventType } from '../../../../protocol/jam/generated/jam-types.ts';

/** The Connect protocol version this server speaks. */
export const CONNECT_VERSION = 1;

/** Close codes on a Connect socket (CONNECT.md). */
export const CONNECT_CLOSE = {
  normal: 1000,
  goingAway: 1001,
  handshakeTimeout: 4000,
  handshakeFailed: 4001,
  protocolViolation: 4002,
  removed: 4003,
  codeNotFound: 4004,
  replaced: 4005,
  retired: 4006,
  groupFull: 4007,
  flood: 4008,
} as const;

type Phase = 'handshake' | 'member' | 'pairing' | 'closed';

/** One socket. */
interface CConn {
  id: number;
  ws: WebSocket;
  ip: string;
  phase: Phase;
  nonce: string | null;
  bProved: boolean;
  frames: TokenBucket;
  pings: TokenBucket;
  relays: TokenBucket;
  /** Relayed bytes times recipients (broadcast fan-out budget, ADR-0230). */
  relayBytes: TokenBucket;
  pairStarts: TokenBucket;
  bAlive: boolean;
  bClosing: boolean;
  handshakeTimer: NodeJS.Timeout | null;
  /** Member sockets. */
  groupId: string | null;
  deviceId: string | null;
  /** Pairing socket: the pairing it redeemed. Member socket: the code it shows (one at a time). */
  pairId: string | null;
}

/** One group, while anyone is in it (and remembered empty for its denylist). */
interface Group {
  id: string;
  devices: Map<string, CConn>;
  /** Device ids removed from this group (remove_device). */
  denied: Set<string>;
  /** When the group last had a device in it (for forgetting empty groups). */
  lastSeenMs: number;
}

/** One pairing attempt. */
interface Pairing {
  id: string;
  groupId: string;
  inviter: CConn;
  /** SHA-256 of the code while it can still be redeemed; null once burned. */
  codeHash: string | null;
  joiner: CConn | null;
  stage: 'code' | 'requested' | 'keyed' | 'revealed';
  timer: NodeJS.Timeout;
}

/** The Connect half of the server. */
export class ConnectGateway {
  private readonly Config: JamConfig;
  private readonly Proto: Protocol;
  private readonly Wss: WebSocketServer;
  private readonly Conns = new Set<CConn>();
  private readonly Groups = new Map<string, Group>();
  private readonly Pairings = new Map<string, Pairing>();
  /** SHA-256 of a redeemable code -> pairing id. */
  private readonly Codes = new Map<string, string>();
  /** Retired group ids -> until when (ms). */
  private readonly Retired = new Map<string, number>();
  private readonly PairHelloPerIp: BucketMap;
  private readonly PairHelloGlobal: TokenBucket;
  private readonly PerIp = new Map<string, number>();
  private Heartbeat: NodeJS.Timeout | null = null;
  private Sweeper: NodeJS.Timeout | null = null;
  private NextConn = 1;
  /** Outgoing frames that failed schema validation (validateOutgoing); tests assert zero. */
  OutgoingViolations = 0;

  constructor(config: JamConfig, protocol: Protocol) {
    this.Config = config;
    this.Proto = protocol;
    this.PairHelloPerIp = new BucketMap(config.connectPairHelloBucket);
    this.PairHelloGlobal = new TokenBucket(config.connectPairGlobalBucket[0], config.connectPairGlobalBucket[1]);
    const options = {
      noServer: true,
      clientTracking: false,
      perMessageDeflate: false,
      maxPayload: config.connectMaxMessageBytes,
      autoPong: true,
      maxPendingAutoPongs: 8,
      maxFragments: 64,
      skipUTF8Validation: false,
      allowSynchronousEvents: false,
    };
    this.Wss = new WebSocketServer(options as ConstructorParameters<typeof WebSocketServer>[0]);
  }

  Start(): void {
    this.Heartbeat = setInterval(() => this.Beat(), this.Config.heartbeatIntervalMs);
    this.Heartbeat.unref();
    this.Sweeper = setInterval(() => this.Sweep(), Math.min(this.Config.sweepIntervalMs, 60000));
    this.Sweeper.unref();
  }

  Stop(): void {
    if (this.Heartbeat) clearInterval(this.Heartbeat);
    if (this.Sweeper) clearInterval(this.Sweeper);
    for (const p of this.Pairings.values()) clearTimeout(p.timer);
    for (const c of this.Conns) c.ws.terminate();
    this.Conns.clear();
    this.Groups.clear();
    this.Pairings.clear();
    this.Codes.clear();
    this.Wss.close();
  }

  /** Open Connect sockets (tests). */
  ConnectionCount(): number {
    return this.Conns.size;
  }

  /** Groups with at least one device online (tests). */
  OnlineGroupCount(): number {
    let n = 0;
    for (const g of this.Groups.values()) if (g.devices.size > 0) n++;
    return n;
  }

  /** Removed device ids remembered across all groups (tests). */
  DeniedCount(): number {
    let n = 0;
    for (const g of this.Groups.values()) n += g.denied.size;
    return n;
  }

  /** Redeemable codes right now (tests). */
  ActiveCodeCount(): number {
    return this.Codes.size;
  }

  /** Upgrades a request the edge matched to /v1/connect/ws and whose Origin it checked. */
  HandleUpgrade(req: IncomingMessage, socket: Duplex, head: Buffer, ip: string): void {
    const perIp = this.PerIp.get(ip) ?? 0;
    if (perIp >= this.Config.maxConnectionsPerIp || this.Conns.size >= this.Config.maxConnectionsTotal) {
      socket.end('HTTP/1.1 429 Too Many Requests\r\nConnection: close\r\nContent-Length: 0\r\n\r\n');
      return;
    }
    this.Wss.handleUpgrade(req, socket, head, (ws) => this.OnConnection(ws, ip));
  }

  private OnConnection(ws: WebSocket, ip: string): void {
    const c: CConn = {
      id: this.NextConn++,
      ws,
      ip,
      phase: 'handshake',
      nonce: randomSecret(),
      bProved: false,
      frames: new TokenBucket(this.Config.frameBucket[0], this.Config.frameBucket[1]),
      pings: new TokenBucket(this.Config.pingBucket[0], this.Config.pingBucket[1]),
      relays: new TokenBucket(this.Config.connectRelayBucket[0], this.Config.connectRelayBucket[1]),
      relayBytes: new TokenBucket(this.Config.connectRelayBytesBucket[0], this.Config.connectRelayBytesBucket[1]),
      pairStarts: new TokenBucket(this.Config.connectPairStartBucket[0], this.Config.connectPairStartBucket[1]),
      bAlive: true,
      bClosing: false,
      handshakeTimer: null,
      groupId: null,
      deviceId: null,
      pairId: null,
    };
    this.Conns.add(c);
    this.PerIp.set(ip, (this.PerIp.get(ip) ?? 0) + 1);
    c.handshakeTimer = setTimeout(() => {
      if (c.phase === 'handshake') this.CloseConn(c, CONNECT_CLOSE.handshakeTimeout, 'handshake timeout');
    }, this.Config.handshakeTimeoutMs);
    c.handshakeTimer.unref();
    ws.on('pong', () => (c.bAlive = true));
    ws.on('message', (data, isBinary) => this.OnFrame(c, data, isBinary));
    ws.on('close', () => this.OnClose(c));
    ws.on('error', () => ws.terminate());
    this.Send(c, 'challenge', { nonce: c.nonce!, connect: CONNECT_VERSION, server_time_ms: serverNow() });
  }

  private OnFrame(c: CConn, data: RawData, isBinary: boolean): void {
    if (c.phase === 'closed' || c.bClosing) return;
    if (c.frames.Take() !== 0) return this.CloseConn(c, CONNECT_CLOSE.flood, 'too many frames');
    if (isBinary) return this.CloseConn(c, CONNECT_CLOSE.protocolViolation, 'binary frames are not part of the protocol');
    const text = Array.isArray(data) ? Buffer.concat(data).toString('utf8') : Buffer.from(data as ArrayBuffer).toString('utf8');
    const parsed = this.Proto.ParseConnectClientFrame(text);
    if (!parsed.ok) {
      if (c.phase === 'handshake') return this.CloseConn(c, CONNECT_CLOSE.handshakeFailed, 'invalid hello');
      return this.Error(c, 'bad_request', parsed.error.slice(0, 200), parsed.seq);
    }
    const msg = parsed.message;
    if (c.phase === 'handshake') return this.OnHandshakeFrame(c, msg);
    if (msg.type === 'ping') {
      const wait = c.pings.Take();
      if (wait !== 0) return this.Error(c, 'rate_limited', 'too many pings', msg.seq, wait);
      return this.Send(c, 'pong', { ping_id: msg.payload.ping_id, client_ts: msg.payload.client_ts, server_time_ms: serverNow() });
    }
    if (c.phase === 'pairing') return this.OnPairingFrame(c, msg);
    this.OnMemberFrame(c, msg);
  }

  private OnHandshakeFrame(c: CConn, msg: ConnectClientMessage): void {
    if (msg.type === 'server_auth' && !c.bProved && this.Config.serverIdentity) {
      c.bProved = true;
      return this.Send(c, 'server_proof', this.Config.serverIdentity.Prove('connect', '', msg.payload.nonce));
    }
    if (msg.type !== 'hello' && msg.type !== 'pair_hello') return this.CloseConn(c, CONNECT_CLOSE.handshakeFailed, 'hello expected');
    if (msg.payload.connect !== CONNECT_VERSION) {
      this.Error(c, 'unsupported_protocol', `this server speaks Connect ${CONNECT_VERSION}`, msg.seq);
      return this.CloseConn(c, CONNECT_CLOSE.handshakeFailed, 'unsupported protocol');
    }
    const nonce = c.nonce;
    c.nonce = null;
    if (c.handshakeTimer) clearTimeout(c.handshakeTimer);

    if (msg.type === 'pair_hello') {
      // The brute-force limits come first, before the code is even looked at.
      const perIp = this.PairHelloPerIp.Take(c.ip);
      const global = perIp === 0 ? this.PairHelloGlobal.Take() : 0;
      if (perIp !== 0 || global !== 0) {
        log('warn', 'connect.pair_rate_limited', { scope: perIp !== 0 ? 'ip' : 'global' });
        this.Error(c, 'rate_limited', 'too many pairing attempts', msg.seq, Math.max(perIp, global));
        return this.CloseConn(c, CONNECT_CLOSE.handshakeFailed, 'rate limited');
      }
      const hash = hashSecret(msg.payload.code);
      const pairId = this.Codes.get(hash);
      const p = pairId ? this.Pairings.get(pairId) : undefined;
      if (!p || p.stage !== 'code') {
        log('info', 'connect.pair_code_miss');
        this.Error(c, 'not_found', 'no such code (it may have expired)', msg.seq);
        return this.CloseConn(c, CONNECT_CLOSE.codeNotFound, 'code not found');
      }
      // Single use: burned now, whatever happens next.
      this.Codes.delete(hash);
      p.codeHash = null;
      p.joiner = c;
      p.stage = 'requested';
      clearTimeout(p.timer);
      p.timer = setTimeout(() => this.EndPairing(p, 'expired'), this.Config.connectPairTtlMs);
      p.timer.unref();
      c.phase = 'pairing';
      c.pairId = p.id;
      log('info', 'connect.pair_redeemed', { pair: p.id });
      this.Send(c, 'pair_waiting', { pair_id: p.id });
      this.Send(p.inviter, 'pair_request', { pair_id: p.id, commitment: msg.payload.commitment });
      return;
    }

    const h = msg.payload;
    if (!nonce || !verifyEd25519(h.public_key, h.signature, connectHelloSigningInput(nonce, h.public_key))) {
      this.Error(c, 'handshake_failed', 'bad signature', msg.seq);
      return this.CloseConn(c, CONNECT_CLOSE.handshakeFailed, 'bad signature');
    }
    const groupId = connectGroupIdFor(h.group_token);
    const retiredUntil = this.Retired.get(groupId);
    if (retiredUntil !== undefined && retiredUntil > Date.now()) {
      this.Error(c, 'group_retired', 'this group was replaced: pair this device again', msg.seq);
      return this.CloseConn(c, CONNECT_CLOSE.retired, 'group retired');
    }
    let g = this.Groups.get(groupId);
    if (!g) {
      if (this.Groups.size >= this.Config.connectMaxGroups) this.ForgetEmptyGroups(true);
      if (this.Groups.size >= this.Config.connectMaxGroups) {
        this.Error(c, 'rate_limited', 'server busy', msg.seq, 60000);
        return this.CloseConn(c, CONNECT_CLOSE.handshakeFailed, 'capacity');
      }
      g = { id: groupId, devices: new Map(), denied: new Set(), lastSeenMs: Date.now() };
      this.Groups.set(groupId, g);
    }
    const deviceId = connectDeviceIdFor(groupId, h.public_key);
    if (g.denied.has(deviceId)) {
      this.Error(c, 'forbidden', 'this device was removed from the group', msg.seq);
      return this.CloseConn(c, CONNECT_CLOSE.removed, 'removed');
    }
    const previous = g.devices.get(deviceId);
    if (previous) {
      // The same key again (a restart, a reconnect racing the old socket): the newest wins.
      g.devices.delete(deviceId);
      previous.groupId = null;
      this.CloseConn(previous, CONNECT_CLOSE.replaced, 'replaced by a newer connection');
    } else if (g.devices.size >= this.Config.connectMaxDevices) {
      this.Error(c, 'group_full', `at most ${this.Config.connectMaxDevices} devices at once`, msg.seq);
      return this.CloseConn(c, CONNECT_CLOSE.groupFull, 'group full');
    }
    c.phase = 'member';
    c.groupId = groupId;
    c.deviceId = deviceId;
    const others = [...g.devices.keys()];
    g.devices.set(deviceId, c);
    g.lastSeenMs = Date.now();
    this.Send(c, 'welcome', {
      device_id: deviceId,
      server_time_ms: serverNow(),
      devices: others,
      limits: {
        max_devices: this.Config.connectMaxDevices,
        relay_burst: this.Config.connectRelayBucket[0],
        relay_per_s: this.Config.connectRelayBucket[1],
        max_frame_bytes: this.Config.connectMaxMessageBytes,
        pair_code_ttl_ms: this.Config.connectPairCodeTtlMs,
        pair_ttl_ms: this.Config.connectPairTtlMs,
      },
    });
    if (!previous) for (const o of g.devices.values()) if (o !== c) this.Send(o, 'device_online', { device_id: deviceId });
    log('info', 'connect.joined', { group: groupId.slice(0, 6), devices: g.devices.size });
  }

  private OnMemberFrame(c: CConn, msg: ConnectClientMessage): void {
    const g = c.groupId ? this.Groups.get(c.groupId) : undefined;
    if (!g || !c.deviceId) return this.CloseConn(c, CONNECT_CLOSE.handshakeFailed, 'not in a group');
    switch (msg.type) {
      case 'relay': {
        const wait = c.relays.Take();
        if (wait !== 0) return this.Error(c, 'rate_limited', 'too many messages', msg.seq, wait);
        const to = msg.payload.to;
        const size = msg.payload.box.n.length + msg.payload.box.c.length;
        if (to !== undefined) {
          const target = g.devices.get(to);
          if (!target || target === c) return this.Error(c, 'not_found', 'that device is not online', msg.seq);
          const waitBytes = c.relayBytes.TakeN(size);
          if (waitBytes !== 0) return this.Error(c, 'rate_limited', 'too much data', msg.seq, waitBytes);
          return this.Send(target, 'relay', { from: c.deviceId, to_all: false, box: msg.payload.box });
        }
        // A broadcast costs its size once per recipient: one 64 KiB frame to 9 devices is 576 KiB
        // of egress, so the frame budget alone would let a group amplify ninefold (ADR-0230).
        const waitBytes = c.relayBytes.TakeN(size * Math.max(1, g.devices.size - 1));
        if (waitBytes !== 0) return this.Error(c, 'rate_limited', 'too much data', msg.seq, waitBytes);
        for (const o of g.devices.values()) if (o !== c) this.Send(o, 'relay', { from: c.deviceId, to_all: true, box: msg.payload.box });
        return;
      }
      case 'pair_start': {
        const wait = c.pairStarts.Take();
        if (wait !== 0) return this.Error(c, 'rate_limited', 'wait a moment before asking for another code', msg.seq, wait);
        if (c.pairId) {
          const old = this.Pairings.get(c.pairId);
          if (old) this.EndPairing(old, 'replaced');
        }
        let active = 0;
        for (const p of this.Pairings.values()) if (p.groupId === g.id) active++;
        if (active >= this.Config.connectMaxPairingsPerGroup) return this.Error(c, 'rate_limited', 'too many pairings at once', msg.seq, 10000);
        let code = randomPairCode();
        while (this.Codes.has(hashSecret(code))) code = randomPairCode();
        const p: Pairing = {
          id: randomId(),
          groupId: g.id,
          inviter: c,
          codeHash: hashSecret(code),
          joiner: null,
          stage: 'code',
          timer: setTimeout(() => this.EndPairing(p, 'expired'), this.Config.connectPairCodeTtlMs),
        };
        p.timer.unref();
        this.Pairings.set(p.id, p);
        this.Codes.set(p.codeHash!, p.id);
        c.pairId = p.id;
        // Never log the code itself.
        log('info', 'connect.pair_code', { pair: p.id });
        return this.Send(c, 'pair_code', { pair_id: p.id, code, expires_at_ms: serverNow() + this.Config.connectPairCodeTtlMs });
      }
      case 'pair_key': {
        const p = this.Pairings.get(msg.payload.pair_id);
        if (!p || p.inviter !== c || p.stage !== 'requested' || !p.joiner) return this.Error(c, 'not_found', 'no such pairing step', msg.seq);
        p.stage = 'keyed';
        return this.Send(p.joiner, 'pair_key', { pair_id: p.id, public_key: msg.payload.public_key });
      }
      case 'pair_grant': {
        const p = this.Pairings.get(msg.payload.pair_id);
        if (!p || p.inviter !== c || p.stage !== 'revealed' || !p.joiner) return this.Error(c, 'not_found', 'no such pairing step', msg.seq);
        const joiner = p.joiner;
        this.Send(joiner, 'pair_granted', { pair_id: p.id, grant: msg.payload.grant });
        this.EndPairing(p, 'completed');
        log('info', 'connect.pair_granted', { pair: p.id });
        return;
      }
      case 'pair_cancel': {
        const id = msg.payload.pair_id;
        const p = id ? this.Pairings.get(id) : undefined;
        if (!p || p.inviter !== c) return this.Error(c, 'not_found', 'no such pairing', msg.seq);
        return this.EndPairing(p, 'declined');
      }
      case 'remove_device': {
        const target = msg.payload.device_id;
        if (target === c.deviceId) return this.Error(c, 'bad_request', 'use leave for this device', msg.seq);
        // Bounded: anyone can make a group, so made-up ids must not grow memory (ADR-0230). The
        // denylist only bridges the moment until the rekey and retire; the oldest entry goes first.
        g.denied.delete(target);
        g.denied.add(target);
        while (g.denied.size > this.Config.connectMaxDeniedPerGroup) {
          const oldest = g.denied.values().next().value;
          if (oldest === undefined) break;
          g.denied.delete(oldest);
        }
        const conn = g.devices.get(target);
        if (conn) {
          g.devices.delete(target);
          conn.groupId = null;
          this.Error(conn, 'forbidden', 'this device was removed from the group');
          this.CloseConn(conn, CONNECT_CLOSE.removed, 'removed');
          for (const o of g.devices.values()) this.Send(o, 'device_offline', { device_id: target, reason: 'removed' });
        }
        log('info', 'connect.device_removed', { group: g.id.slice(0, 6) });
        return this.Send(c, 'ack', { re_seq: msg.seq });
      }
      case 'retire': {
        this.Retired.set(g.id, Date.now() + this.Config.connectRetireTtlMs);
        for (const p of [...this.Pairings.values()]) if (p.groupId === g.id) this.EndPairing(p, 'cancelled');
        for (const o of [...g.devices.values()]) {
          o.groupId = null;
          if (o !== c) this.Error(o, 'group_retired', 'this group was replaced: pair this device again');
          this.CloseConn(o, CONNECT_CLOSE.retired, 'group retired');
        }
        g.devices.clear();
        this.Groups.delete(g.id);
        log('info', 'connect.group_retired', { group: g.id.slice(0, 6) });
        return;
      }
      case 'leave':
        return this.CloseConn(c, CONNECT_CLOSE.normal, 'left');
      default:
        return this.Error(c, 'bad_request', 'not allowed on a device socket', msg.seq);
    }
  }

  private OnPairingFrame(c: CConn, msg: ConnectClientMessage): void {
    const p = c.pairId ? this.Pairings.get(c.pairId) : undefined;
    if (!p || p.joiner !== c) return this.CloseConn(c, CONNECT_CLOSE.normal, 'pairing over');
    switch (msg.type) {
      case 'pair_reveal':
        if (p.stage !== 'keyed') return this.Error(c, 'bad_request', 'wait for pair_key', msg.seq);
        p.stage = 'revealed';
        return this.Send(p.inviter, 'pair_reveal', { pair_id: p.id, public_key: msg.payload.public_key, nonce: msg.payload.nonce, info: msg.payload.info });
      case 'pair_cancel':
        return this.EndPairing(p, 'cancelled');
      default:
        return this.Error(c, 'bad_request', 'not allowed on a pairing socket', msg.seq);
    }
  }

  /** Ends a pairing: tells both sides (each with its own reason) and closes the joiner's socket. */
  private EndPairing(p: Pairing, reason: 'declined' | 'expired' | 'cancelled' | 'peer_left' | 'completed' | 'replaced'): void {
    if (!this.Pairings.delete(p.id)) return;
    clearTimeout(p.timer);
    if (p.codeHash) this.Codes.delete(p.codeHash);
    if (p.inviter.pairId === p.id) p.inviter.pairId = null;
    if (reason !== 'completed') {
      if (p.inviter.phase === 'member') this.Send(p.inviter, 'pair_ended', { pair_id: p.id, reason: reason === 'declined' ? 'cancelled' : reason });
      if (p.joiner) this.Send(p.joiner, 'pair_ended', { pair_id: p.id, reason });
    } else if (p.inviter.phase === 'member') {
      this.Send(p.inviter, 'pair_ended', { pair_id: p.id, reason: 'completed' });
    }
    if (p.joiner) {
      p.joiner.pairId = null;
      this.CloseConn(p.joiner, CONNECT_CLOSE.normal, 'pairing over');
    }
  }

  private OnClose(c: CConn): void {
    const was = c.phase;
    c.phase = 'closed';
    if (c.handshakeTimer) clearTimeout(c.handshakeTimer);
    if (!this.Conns.delete(c)) return;
    const n = (this.PerIp.get(c.ip) ?? 1) - 1;
    if (n <= 0) this.PerIp.delete(c.ip);
    else this.PerIp.set(c.ip, n);
    if (c.pairId) {
      const p = this.Pairings.get(c.pairId);
      if (p) this.EndPairing(p, 'peer_left');
    }
    if (was === 'member' && c.groupId && c.deviceId) {
      const g = this.Groups.get(c.groupId);
      if (g && g.devices.get(c.deviceId) === c) {
        g.devices.delete(c.deviceId);
        g.lastSeenMs = Date.now();
        for (const o of g.devices.values()) this.Send(o, 'device_offline', { device_id: c.deviceId, reason: c.bClosing ? 'left' : 'disconnected' });
      }
    }
    // A member that was showing a code: the pairing goes with it.
    for (const p of [...this.Pairings.values()]) if (p.inviter === c) this.EndPairing(p, 'peer_left');
  }

  private CloseConn(c: CConn, code: number, reason: string): void {
    if (c.bClosing || c.phase === 'closed') return;
    c.bClosing = true;
    c.ws.close(code, reason);
    setTimeout(() => c.ws.terminate(), 2000).unref();
  }

  private Error(c: CConn, code: ConnectServerEventMap['error']['code'], message: string, reSeq?: number, retryAfterMs?: number): void {
    const payload: ConnectServerEventMap['error'] = { code, message };
    if (reSeq !== undefined) payload.re_seq = reSeq;
    if (retryAfterMs !== undefined) payload.retry_after_ms = Math.min(retryAfterMs, 86400000);
    this.Send(c, 'error', payload);
  }

  private Send<K extends ConnectServerEventType>(c: CConn, type: K, payload: ConnectServerEventMap[K]): void {
    if (c.ws.readyState !== c.ws.OPEN) return;
    const frame = { type, seq: 0, ts: serverNow(), payload };
    if (this.Config.validateOutgoing) {
      const r = this.Proto.ValidateConnectServerMessage(frame);
      if (!r.ok) {
        this.OutgoingViolations++;
        log('error', 'connect.invalid_outgoing', { type, err: r.error });
      }
    }
    if (c.ws.bufferedAmount > this.Config.maxBufferedBytes) {
      c.ws.terminate();
      return;
    }
    c.ws.send(JSON.stringify(frame));
  }

  private Beat(): void {
    for (const c of this.Conns) {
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

  /** Forgets retired ids past their time and empty groups with nothing worth remembering. */
  private Sweep(): void {
    const now = Date.now();
    for (const [id, until] of this.Retired) if (until <= now) this.Retired.delete(id);
    while (this.Retired.size > this.Config.connectMaxGroups * 10) {
      const first = this.Retired.keys().next().value;
      if (first === undefined) break;
      this.Retired.delete(first);
    }
    this.ForgetEmptyGroups(false);
  }

  private ForgetEmptyGroups(bUnderPressure: boolean): void {
    const now = Date.now();
    for (const [id, g] of this.Groups) {
      if (g.devices.size > 0) continue;
      const bStale = now - g.lastSeenMs > this.Config.connectRetireTtlMs;
      if (g.denied.size === 0 || bStale || bUnderPressure) this.Groups.delete(id);
    }
  }
}
