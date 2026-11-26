/**
 * Integration-test harness: a real server on an ephemeral localhost port, real WebSocket clients
 * (ws) with real Ed25519 keys, real HTTP (fetch). No mocks (doc §17).
 *
 * Every frame a TestClient receives is validated against the protocol schemas and checked for
 * seq gaps, so each FR test also proves the server speaks the contract.
 */
import '../src/env.ts';
import { after } from 'node:test';
import { request as httpRequest } from 'node:http';
import { generateKeyPairSync, sign, type KeyObject } from 'node:crypto';
import WebSocket from 'ws';
import { startJamServer, type JamServer } from '../src/server.ts';
import type { JamConfig } from '../src/config.ts';
import { Protocol } from '../src/protocol/Protocol.ts';
import { setLogLevel } from '../src/util/log.ts';
import { startSplit, testRedis } from './split/topology.ts';
import type {
  ClientCommandMap, ClientCommandType, CreateRoomResponse, ServerEventMap, ServerEventType, ServerMessage, Track,
} from '../../../protocol/jam/generated/jam-types.ts';

setLogLevel('error');
const protocol = new Protocol();

/** Fast timers for tests; each FR test overrides what it exercises. */
export const TEST_CONFIG: Partial<JamConfig> = {
  host: '127.0.0.1',
  port: 0,
  failoverGraceMs: 300,
  idleTtlMs: 60000,
  sweepIntervalMs: 60000,
  transitionLeadMs: 500,
  handshakeTimeoutMs: 2000,
  heartbeatIntervalMs: 60000,
  reactionWindowMs: 50,
  validateOutgoing: true,
};

/** True when the suite runs against the split deployment on Redis (npm run test:split). */
export const SPLIT = process.env['JAM_TEST_TOPOLOGY'] === 'split';

/** Starts a server with the test defaults plus overrides (the split topology under test:split). */
export async function startServer(overrides: Partial<JamConfig> = {}): Promise<JamServer> {
  let s: JamServer;
  if (SPLIT) {
    const redis = testRedis();
    if (!redis) throw new Error('JAM_TEST_TOPOLOGY=split needs JAM_TEST_REDIS');
    s = await startSplit({ ...TEST_CONFIG, ...overrides }, redis);
  } else {
    s = await startJamServer({ ...TEST_CONFIG, ...overrides });
  }
  live.add(s);
  const close = s.close;
  s.close = async () => {
    if (!live.delete(s)) return;
    await close();
  };
  return s;
}

/** Servers not yet closed; a failed assertion skips teardown, so the file's root hook closes them. */
const live = new Set<JamServer>();
after(async () => {
  for (const s of [...live]) await s.close();
});

/** Polls until fn returns a truthy value (never assert after a fixed sleep: TESTING.md). */
export async function eventually<T>(fn: () => T | undefined | null | false, timeoutMs = 3000, what = 'condition'): Promise<T> {
  const deadline = Date.now() + timeoutMs;
  for (;;) {
    const v = fn();
    if (v) return v;
    if (Date.now() > deadline) throw new Error(`timed out waiting for ${what}`);
    await new Promise((r) => setTimeout(r, 5));
  }
}

/**
 * HTTP helper: JSON in and out, over node:http. Not fetch: undici refuses the WHATWG "bad ports"
 * (6000, 6665-6669, 10080, ...), and an ephemeral port lands on one now and then.
 */
export function rest(server: JamServer, method: string, path: string, body?: unknown, headers: Record<string, string> = {}): Promise<{ status: number; body: any; headers: Headers }> {
  const h: Record<string, string> = { ...headers };
  const payload = body === undefined ? undefined : typeof body === 'string' ? body : JSON.stringify(body);
  if (payload !== undefined) {
    h['Content-Type'] ??= 'application/json';
    h['Content-Length'] = String(Buffer.byteLength(payload));
  }
  return new Promise((resolve, reject) => {
    const req = httpRequest({ host: '127.0.0.1', port: server.port, method, path, headers: h, agent: false }, (res) => {
      const chunks: Buffer[] = [];
      res.on('data', (c: Buffer) => chunks.push(c));
      res.on('end', () => {
        const text = Buffer.concat(chunks).toString('utf8');
        let parsed: unknown = text;
        try {
          parsed = JSON.parse(text);
        } catch {
          // not JSON
        }
        const out = new Headers();
        for (const [k, v] of Object.entries(res.headers)) if (typeof v === 'string') out.set(k, v);
        resolve({ status: res.statusCode ?? 0, body: parsed, headers: out });
      });
    });
    req.on('error', (e: NodeJS.ErrnoException) => {
      // The server may answer 413 and close while we're still writing the body.
      if (e.code === 'EPIPE' || e.code === 'ECONNRESET') return;
      reject(e);
    });
    if (payload !== undefined) req.write(payload);
    req.end();
  });
}

/** POST /v1/rooms. */
export async function createRoom(server: JamServer, name = 'Test jam'): Promise<CreateRoomResponse> {
  const r = await rest(server, 'POST', '/v1/rooms', { room_name: name });
  if (r.status !== 201) throw new Error(`create room failed: ${r.status} ${JSON.stringify(r.body)}`);
  const v = protocol.ValidateRest('CreateRoomResponse', r.body);
  if (!v.ok) throw new Error(`CreateRoomResponse invalid: ${v.error}`);
  return r.body as CreateRoomResponse;
}

/** A track with a valid shape. */
export function track(n: number, extra: Partial<Track> = {}): Track {
  const id = `vid${String(n).padStart(8, '0')}`.slice(0, 11);
  return { video_id: id, title: `Track ${n}`, artist: 'Artist', duration_ms: 180000, ...extra };
}

/** One install: an Ed25519 key pair. */
export class Identity {
  readonly PublicKey: string;
  private readonly PrivateKey: KeyObject;

  constructor() {
    const { publicKey, privateKey } = generateKeyPairSync('ed25519');
    this.PublicKey = (publicKey.export({ format: 'jwk' }) as { x: string }).x;
    this.PrivateKey = privateKey;
  }

  /** Signs the hello input for a room and nonce. */
  SignHello(sessionId: string, nonce: string): string {
    const data = Buffer.from(`unrecorded-jam-v1\nhello\n${sessionId}\n${nonce}\n${this.PublicKey}`, 'utf8');
    return sign(null, data, this.PrivateKey).toString('base64url');
  }
}

/** Options for TestClient.Join. */
export interface JoinOptions {
  displayName?: string;
  hostToken?: string;
  avatarUrl?: string;
  channelId?: string;
  identity?: Identity;
  origin?: string;
  /** Override the signature (bad-signature tests). */
  signature?: (nonce: string) => string;
  /** Stop after the challenge; don't send hello. */
  bNoHello?: boolean;
  protocolVersion?: number;
}

type Msg = ServerMessage;

/** A participant: one WebSocket with protocol checks on every inbound frame. */
export class TestClient {
  readonly Ws: WebSocket;
  readonly Id: Identity;
  readonly Messages: Msg[] = [];
  readonly SchemaErrors: string[] = [];
  readonly SeqGaps: string[] = [];
  ParticipantId = '';
  ParticipantToken = '';
  HostToken = '';
  Closed: { code: number; reason: string } | null = null;
  private LastSeq = -1;
  private ClientSeq = 0;
  private Cursor = 0;

  private constructor(ws: WebSocket, id: Identity) {
    this.Ws = ws;
    this.Id = id;
    ws.on('message', (data) => {
      const msg = JSON.parse(data.toString()) as Msg;
      const v = protocol.ValidateServerMessage(msg);
      if (!v.ok) this.SchemaErrors.push(`${msg.type}: ${v.error}`);
      // The client algorithm (JAM_PROTOCOL.md): the first snapshot sets the baseline; after it,
      // seq > last + 1 is a missed broadcast.
      if (msg.type === 'state_snapshot' && this.LastSeq < 0) this.LastSeq = msg.seq;
      else if (this.LastSeq >= 0) {
        if (msg.seq > this.LastSeq + 1) this.SeqGaps.push(`${this.LastSeq} -> ${msg.seq} (${msg.type})`);
        if (msg.seq > this.LastSeq) this.LastSeq = msg.seq;
      }
      if (msg.type === 'host_granted') this.HostToken = msg.payload.host_token;
      this.Messages.push(msg);
    });
    ws.on('close', (code, reason) => (this.Closed = { code, reason: reason.toString() }));
    ws.on('error', () => undefined);
  }

  /** Opens a socket to a room and runs the handshake. Resolves after welcome + snapshot, or a close. */
  static async Join(server: JamServer, sessionId: string, joinToken: string, opts: JoinOptions = {}): Promise<TestClient> {
    const headers: Record<string, string> = {};
    if (opts.origin) headers['Origin'] = opts.origin;
    const ws = new WebSocket(`ws://127.0.0.1:${server.port}/v1/rooms/${sessionId}/ws`, { headers, perMessageDeflate: false });
    const c = new TestClient(ws, opts.identity ?? new Identity());
    await new Promise<void>((resolve, reject) => {
      ws.once('open', () => resolve());
      ws.once('unexpected-response', (_req, res) => reject(new Error(`upgrade refused: ${res.statusCode}`)));
      ws.once('error', reject);
    });
    const challenge = await c.Next('challenge');
    if (opts.bNoHello) return c;
    const nonce = challenge.payload.nonce;
    const hello: ClientCommandMap['hello'] = {
      protocol: opts.protocolVersion ?? 1,
      join_token: joinToken,
      public_key: c.Id.PublicKey,
      signature: opts.signature ? opts.signature(nonce) : c.Id.SignHello(sessionId, nonce),
      display_name: opts.displayName ?? 'Guest',
    };
    if (opts.hostToken) hello.host_token = opts.hostToken;
    if (opts.avatarUrl) hello.avatar_url = opts.avatarUrl;
    if (opts.channelId) hello.channel_id = opts.channelId;
    c.Send('hello', hello);
    await eventually(() => c.Closed || c.Messages.some((m) => m.type === 'state_snapshot'), 3000, 'snapshot or close');
    const welcome = c.Messages.find((m) => m.type === 'welcome');
    if (welcome && welcome.type === 'welcome') {
      c.ParticipantId = welcome.payload.participant_id;
      c.ParticipantToken = welcome.payload.participant_token;
    }
    return c;
  }

  /** Sends a command; returns its client seq. */
  Send<K extends ClientCommandType>(type: K, payload: ClientCommandMap[K]): number {
    const seq = ++this.ClientSeq;
    this.Ws.send(JSON.stringify({ type, seq, ts: Date.now(), payload }));
    return seq;
  }

  /** Sends raw text (malformed-frame tests). */
  SendRaw(text: string | Buffer): void {
    this.Ws.send(text);
  }

  /** Waits for the next message of a type after the cursor, and moves the cursor past it. */
  async Next<K extends ServerEventType>(type: K, pred: (p: ServerEventMap[K]) => boolean = () => true, timeoutMs = 3000): Promise<Extract<Msg, { type: K }>> {
    const found = await eventually(() => {
      for (let i = this.Cursor; i < this.Messages.length; i++) {
        const m = this.Messages[i]!;
        if (m.type === type && pred(m.payload as ServerEventMap[K])) {
          this.Cursor = i + 1;
          return m;
        }
      }
      return undefined;
    }, timeoutMs, `${type}`);
    return found as Extract<Msg, { type: K }>;
  }

  /** Waits for any message (from the start) matching type and predicate, without moving the cursor. */
  async Saw<K extends ServerEventType>(type: K, pred: (p: ServerEventMap[K]) => boolean = () => true, timeoutMs = 3000): Promise<Extract<Msg, { type: K }>> {
    return (await eventually(() => this.Messages.find((m) => m.type === type && pred(m.payload as ServerEventMap[K])), timeoutMs, `${type}`)) as Extract<Msg, { type: K }>;
  }

  /** The ack or error for a command seq. */
  async Reply(seq: number, timeoutMs = 3000): Promise<Extract<Msg, { type: 'ack' }> | Extract<Msg, { type: 'error' }>> {
    return (await eventually(
      () => this.Messages.find((m) => (m.type === 'ack' || m.type === 'error') && m.payload.re_seq === seq),
      timeoutMs,
      `reply to ${seq}`,
    )) as Extract<Msg, { type: 'ack' }> | Extract<Msg, { type: 'error' }>;
  }

  /** The last snapshot received. */
  Snapshot(): Extract<Msg, { type: 'state_snapshot' }>['payload']['room'] {
    const s = [...this.Messages].reverse().find((m) => m.type === 'state_snapshot');
    if (!s || s.type !== 'state_snapshot') throw new Error('no snapshot');
    return s.payload.room;
  }

  /** Resolves with the close code. */
  async WaitClosed(timeoutMs = 3000): Promise<{ code: number; reason: string }> {
    return eventually(() => this.Closed, timeoutMs, 'close');
  }

  /** Closes cleanly from the client side. */
  Close(): void {
    this.Ws.close();
  }

  /** Drops the TCP connection without a close frame (crash, network loss). */
  Kill(): void {
    this.Ws.terminate();
  }

  /** Asserts the stream was schema-valid and gap-free. */
  AssertClean(): void {
    if (this.SchemaErrors.length) throw new Error(`schema violations: ${this.SchemaErrors.join('; ')}`);
    if (this.SeqGaps.length) throw new Error(`seq gaps: ${this.SeqGaps.join('; ')}`);
  }
}

/** Creates a room, joins the host (claiming the seat) and n guests in order. */
export async function roomWith(server: JamServer, guests: number, names: string[] = []): Promise<{ room: CreateRoomResponse; host: TestClient; guests: TestClient[] }> {
  const room = await createRoom(server);
  const host = await TestClient.Join(server, room.session_id, room.join_token, { displayName: 'Host', hostToken: room.host_token });
  host.HostToken = room.host_token;
  const list: TestClient[] = [];
  for (let i = 0; i < guests; i++) {
    list.push(await TestClient.Join(server, room.session_id, room.join_token, { displayName: names[i] ?? `Guest ${i + 1}` }));
  }
  return { room, host, guests: list };
}

/** Closes clients and the server; asserts every client saw a clean stream. */
export async function teardown(server: JamServer, clients: TestClient[]): Promise<void> {
  for (const c of clients) c.Kill();
  await server.close();
  for (const c of clients) c.AssertClean();
  if (server.gateway.OutgoingViolations !== 0) throw new Error(`gateway sent ${server.gateway.OutgoingViolations} invalid frames`);
}
