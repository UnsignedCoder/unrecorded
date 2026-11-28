/**
 * Unrecorded Connect test harness: real sockets on /v1/connect/ws, real keys, and the phone
 * remote's own crypto module (web/connect/connect-crypto.js) for every box, so these tests also
 * prove the remote's crypto against the server. No mocks.
 */
import WebSocket from 'ws';
import { Protocol } from '../../src/protocol/Protocol.ts';
import type { JamServer } from '../../src/server.ts';
import { eventually } from '../helpers.ts';
import * as cc from '../../web/connect/connect-crypto.js';
import type { ConnectClientCommandMap, ConnectClientCommandType, ConnectServerEventMap, ConnectServerEventType, ConnectServerMessage } from '../../../../protocol/jam/generated/jam-types.ts';

const protocol = new Protocol();

export { cc };

/** One socket on /v1/connect/ws, every inbound frame schema-checked. */
export class ConnectSocket {
  readonly Ws: WebSocket;
  readonly Messages: ConnectServerMessage[] = [];
  readonly SchemaErrors: string[] = [];
  Closed: { code: number; reason: string } | null = null;
  private Seq = 0;
  private Cursor = 0;

  private constructor(ws: WebSocket) {
    this.Ws = ws;
    ws.on('message', (data) => {
      const msg = JSON.parse(data.toString()) as ConnectServerMessage;
      const v = protocol.ValidateConnectServerMessage(msg);
      if (!v.ok) this.SchemaErrors.push(`${msg.type}: ${v.error}`);
      this.Messages.push(msg);
    });
    ws.on('close', (code, reason) => (this.Closed = { code, reason: reason.toString() }));
    ws.on('error', () => undefined);
  }

  /** Opens a socket and waits for the challenge. */
  static async Open(server: JamServer, headers: Record<string, string> = {}): Promise<ConnectSocket> {
    const ws = new WebSocket(`ws://127.0.0.1:${server.port}/v1/connect/ws`, { headers, perMessageDeflate: false, maxPayload: 1 << 20 });
    const s = new ConnectSocket(ws);
    await new Promise<void>((resolve, reject) => {
      ws.once('open', () => resolve());
      ws.once('unexpected-response', (_req, res) => reject(new Error(`upgrade refused: ${res.statusCode}`)));
      ws.once('error', reject);
    });
    await s.Next('challenge');
    return s;
  }

  Challenge(): string {
    const c = this.Messages.find((m) => m.type === 'challenge');
    if (!c || c.type !== 'challenge') throw new Error('no challenge');
    return c.payload.nonce;
  }

  Send<K extends ConnectClientCommandType>(type: K, payload: ConnectClientCommandMap[K]): number {
    const seq = ++this.Seq;
    this.Ws.send(JSON.stringify({ type, seq, ts: Date.now(), payload }));
    return seq;
  }

  SendRaw(text: string | Buffer): void {
    this.Ws.send(text);
  }

  async Next<K extends ConnectServerEventType>(type: K, pred: (p: ConnectServerEventMap[K]) => boolean = () => true, timeoutMs = 3000): Promise<Extract<ConnectServerMessage, { type: K }>> {
    return (await eventually(() => {
      for (let i = this.Cursor; i < this.Messages.length; i++) {
        const m = this.Messages[i]!;
        if (m.type === type && pred(m.payload as ConnectServerEventMap[K])) {
          this.Cursor = i + 1;
          return m;
        }
      }
      return undefined;
    }, timeoutMs, type)) as Extract<ConnectServerMessage, { type: K }>;
  }

  Count(type: ConnectServerEventType): number {
    return this.Messages.filter((m) => m.type === type).length;
  }

  async WaitClosed(timeoutMs = 3000): Promise<{ code: number; reason: string }> {
    return eventually(() => this.Closed, timeoutMs, 'close');
  }

  Kill(): void {
    this.Ws.terminate();
  }

  AssertClean(): void {
    if (this.SchemaErrors.length) throw new Error(`schema violations: ${this.SchemaErrors.join('; ')}`);
  }
}

/** A device that knows a group secret: hello, boxes in and out. */
export class Device {
  Secret: Uint8Array;
  Group!: { token: string; boxKey: CryptoKey; groupId: string };
  Key!: { privateKey: CryptoKey; publicKey: string };
  DeviceId = '';
  Socket: ConnectSocket | null = null;
  readonly Boot = cc.newBootId();
  private N = 0;
  readonly Received: Array<{ from: string; kind: string; body: any; toAll: boolean }> = [];

  private constructor(secret: Uint8Array) {
    this.Secret = secret;
  }

  static async Create(secret: Uint8Array = cc.newGroupSecret()): Promise<Device> {
    const d = new Device(secret);
    d.Group = await cc.deriveGroup(secret);
    d.Key = await cc.newDeviceKey();
    return d;
  }

  /** Opens a socket, says hello and waits for welcome (or a close). */
  async Join(server: JamServer, opts: { headers?: Record<string, string>; token?: string } = {}): Promise<ConnectSocket> {
    const s = await ConnectSocket.Open(server, opts.headers);
    this.Socket = s;
    const nonce = s.Challenge();
    s.Send('hello', { connect: 1, group_token: opts.token ?? this.Group.token, public_key: this.Key.publicKey, signature: await cc.signHello(this.Key.privateKey, nonce, this.Key.publicKey) });
    await eventually(() => s.Closed || s.Messages.some((m) => m.type === 'welcome'), 3000, 'welcome or close');
    const w = s.Messages.find((m) => m.type === 'welcome');
    if (w && w.type === 'welcome') this.DeviceId = w.payload.device_id;
    s.Ws.on('message', (data) => void this.OnFrame(data.toString()));
    return s;
  }

  private async OnFrame(text: string): Promise<void> {
    const msg = JSON.parse(text) as ConnectServerMessage;
    if (msg.type !== 'relay') return;
    try {
      const plain = await cc.open(this.Group.boxKey, cc.boxAad(this.Group.groupId, msg.payload.from, msg.payload.to_all ? undefined : this.DeviceId), msg.payload.box);
      const env = JSON.parse(plain);
      this.Received.push({ from: msg.payload.from, kind: env.kind, body: env.body, toAll: msg.payload.to_all });
    } catch {
      this.Received.push({ from: msg.payload.from, kind: '<undecryptable>', body: null, toAll: msg.payload.to_all });
    }
  }

  /** Seals and sends one message to a device (or all). */
  async SendBox(kind: string, body: unknown, to?: string): Promise<void> {
    const plain = cc.envelope(this.Boot, ++this.N, Date.now(), kind, body);
    const box = await cc.seal(this.Group.boxKey, cc.boxAad(this.Group.groupId, this.DeviceId, to), plain);
    this.Socket!.Send('relay', to ? { to, box } : { box });
  }

  async NextBox(kind: string, timeoutMs = 3000): Promise<{ from: string; kind: string; body: any; toAll: boolean }> {
    return eventually(() => this.Received.find((r) => r.kind === kind), timeoutMs, `box ${kind}`);
  }
}

/** The new-device side of a pairing, step by step. */
export class Joiner {
  Socket!: ConnectSocket;
  PairKey!: { privateKey: CryptoKey; publicRaw: Uint8Array; publicKey: string };
  Nonce = cc.randomBytes(16);
  PairId = '';
  Sas = '';
  Key: CryptoKey | null = null;

  static async Start(server: JamServer, code: string, headers: Record<string, string> = {}): Promise<Joiner> {
    const j = new Joiner();
    j.PairKey = await cc.newPairKey();
    j.Socket = await ConnectSocket.Open(server, headers);
    j.Socket.Send('pair_hello', { connect: 1, code, commitment: await cc.commitment(j.PairKey.publicRaw, j.Nonce) });
    return j;
  }

  /** After pair_key: computes the secrets and reveals. */
  async Reveal(name = 'Phone', type = 'phone'): Promise<void> {
    const k = await this.Socket.Next('pair_key');
    this.PairId = k.payload.pair_id;
    const shared = await cc.sharedSecret(this.PairKey.privateKey, k.payload.public_key);
    const s = await cc.pairSecrets(shared, this.PairId, cc.unb64url(k.payload.public_key), this.PairKey.publicRaw, this.Nonce);
    this.Sas = s.sas;
    this.Key = s.key;
    const info = await cc.seal(s.key, cc.PAIR_INFO_AAD, JSON.stringify({ name, type }));
    this.Socket.Send('pair_reveal', { public_key: this.PairKey.publicKey, nonce: cc.b64url(this.Nonce), info });
  }

  /** Waits for the grant and opens it. */
  async Granted(): Promise<{ group_secret: string; name: string }> {
    const g = await this.Socket.Next('pair_granted');
    return JSON.parse(await cc.open(this.Key!, cc.PAIR_GRANT_AAD, g.payload.grant));
  }
}

/** The inviting device's side: answers a request, checks the commitment, returns the check code. */
export async function inviterAnswer(inviter: Device): Promise<{ pairId: string; sas: string; key: CryptoKey; info: { name: string; type: string } }> {
  const s = inviter.Socket!;
  const req = await s.Next('pair_request');
  const pk = await cc.newPairKey();
  s.Send('pair_key', { pair_id: req.payload.pair_id, public_key: pk.publicKey });
  const rev = await s.Next('pair_reveal');
  const joinerPub = cc.unb64url(rev.payload.public_key);
  const nonce = cc.unb64url(rev.payload.nonce);
  if ((await cc.commitment(joinerPub, nonce)) !== req.payload.commitment) throw new Error('commitment mismatch');
  const shared = await cc.sharedSecret(pk.privateKey, rev.payload.public_key);
  const sec = await cc.pairSecrets(shared, req.payload.pair_id, pk.publicRaw, joinerPub, nonce);
  const info = JSON.parse(await cc.open(sec.key, cc.PAIR_INFO_AAD, rev.payload.info));
  return { pairId: req.payload.pair_id, sas: sec.sas, key: sec.key, info };
}

/** Asks for a code on a member socket. */
export async function pairCode(inviter: Device): Promise<{ pair_id: string; code: string; expires_at_ms: number }> {
  inviter.Socket!.Send('pair_start', {});
  return (await inviter.Socket!.Next('pair_code')).payload;
}

/** Full pairing: returns the new device (joined). */
export async function pairNewDevice(server: JamServer, inviter: Device): Promise<Device> {
  const { code } = await pairCode(inviter);
  const j = await Joiner.Start(server, code);
  await j.Socket.Next('pair_waiting');
  const answering = inviterAnswer(inviter);
  await j.Reveal();
  const a = await answering;
  if (a.sas !== j.Sas) throw new Error('check codes differ');
  const grant = await cc.seal(a.key, cc.PAIR_GRANT_AAD, JSON.stringify({ group_secret: cc.b64url(inviter.Secret), name: 'Desk' }));
  inviter.Socket!.Send('pair_grant', { pair_id: a.pairId, grant });
  const g = await j.Granted();
  const d = await Device.Create(cc.unb64url(g.group_secret));
  await d.Join(server);
  return d;
}
