/**
 * A small Jam participant for the chaos scenarios: real WebSocket, real Ed25519 key, seq-gap
 * detection with resync, optional reconnect with the same key, and timestamps on everything.
 */
import { generateKeyPairSync, sign, type KeyObject } from 'node:crypto';
import { request } from 'node:http';
import WebSocket from 'ws';

/** One received frame with its arrival time (Date.now()). */
export interface Seen {
  at: number;
  type: string;
  seq: number;
  payload: any;
}

/** REST POST helper. */
export function post(base: string, path: string, body: unknown, token?: string): Promise<{ status: number; json: any }> {
  const u = new URL(path, base);
  const data = JSON.stringify(body);
  const headers: Record<string, string | number> = { 'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(data) };
  if (token) headers['Authorization'] = `Bearer ${token}`;
  return new Promise((resolve, reject) => {
    const req = request({ host: u.hostname, port: u.port, path: u.pathname, method: 'POST', agent: false, headers }, (res) => {
      const chunks: Buffer[] = [];
      res.on('data', (c: Buffer) => chunks.push(c));
      res.on('end', () => resolve({ status: res.statusCode ?? 0, json: JSON.parse(Buffer.concat(chunks).toString('utf8') || '{}') }));
    });
    req.on('error', reject);
    req.end(data);
  });
}

/** Waits until fn returns something truthy. */
export async function until<T>(fn: () => T | undefined | null | false, timeoutMs: number, what: string): Promise<T> {
  const deadline = Date.now() + timeoutMs;
  for (;;) {
    const v = fn();
    if (v) return v;
    if (Date.now() > deadline) throw new Error(`timed out waiting for ${what}`);
    await new Promise((r) => setTimeout(r, 10));
  }
}

/** A chaos participant. */
export class ChaosClient {
  readonly Seen: Seen[] = [];
  readonly Name: string;
  ParticipantId = '';
  ParticipantToken = '';
  HostToken: string | undefined;
  Gaps = 0;
  Closes: Array<{ at: number; code: number }> = [];
  Joins: number[] = [];
  private Ws: WebSocket | null = null;
  private Seq = 0;
  private LastSeq = -1;
  private readonly PublicKey: string;
  private readonly PrivateKey: KeyObject;
  private bStopped = false;
  private readonly WsBase: string;
  private readonly Room: { session_id: string; join_token: string };
  private readonly bReconnect: boolean;

  constructor(wsBase: string, room: { session_id: string; join_token: string }, name: string, hostToken?: string, bReconnect = true) {
    this.WsBase = wsBase;
    this.Room = room;
    this.bReconnect = bReconnect;
    this.Name = name;
    this.HostToken = hostToken;
    const kp = generateKeyPairSync('ed25519');
    this.PublicKey = (kp.publicKey.export({ format: 'jwk' }) as { x: string }).x;
    this.PrivateKey = kp.privateKey;
  }

  /** Connects and resolves after the first (or next) snapshot. */
  async Join(): Promise<void> {
    const before = this.Joins.length;
    this.Open();
    await until(() => this.Joins.length > before, 15000, `${this.Name} join`);
  }

  private Open(): void {
    const ws = new WebSocket(`${this.WsBase}/v1/rooms/${this.Room.session_id}/ws`, { perMessageDeflate: false });
    this.Ws = ws;
    this.LastSeq = -1;
    ws.on('message', (d) => this.On(JSON.parse(d.toString())));
    ws.on('error', () => undefined);
    ws.on('close', (code) => {
      this.Closes.push({ at: Date.now(), code });
      if (this.Ws === ws) this.Ws = null;
      if (!this.bStopped && this.bReconnect) setTimeout(() => this.Open(), 200 + Math.random() * 300);
    });
  }

  private On(m: { type: string; seq: number; payload: any }): void {
    const at = Date.now();
    this.Seen.push({ at, ...m });
    if (m.type === 'state_snapshot') {
      if (this.LastSeq < 0) this.Joins.push(at);
      this.LastSeq = m.seq;
      return;
    }
    if (this.LastSeq >= 0) {
      if (m.seq > this.LastSeq + 1) {
        this.Gaps++;
        this.Send('resync', {});
      }
      this.LastSeq = Math.max(this.LastSeq, m.seq);
    }
    if (m.type === 'challenge') {
      const data = Buffer.from(`unrecorded-jam-v1\nhello\n${this.Room.session_id}\n${m.payload.nonce}\n${this.PublicKey}`, 'utf8');
      const hello: Record<string, unknown> = { protocol: 1, join_token: this.Room.join_token, public_key: this.PublicKey, signature: sign(null, data, this.PrivateKey).toString('base64url'), display_name: this.Name };
      if (this.HostToken && this.Joins.length === 0) hello['host_token'] = this.HostToken;
      this.Send('hello', hello);
    } else if (m.type === 'welcome') {
      this.ParticipantId = m.payload.participant_id;
      this.ParticipantToken = m.payload.participant_token;
    } else if (m.type === 'host_granted') {
      this.HostToken = m.payload.host_token;
    }
  }

  /** Sends a command; returns its seq. */
  Send(type: string, payload: unknown): number {
    const seq = ++this.Seq;
    if (this.Ws?.readyState === WebSocket.OPEN) this.Ws.send(JSON.stringify({ type, seq, ts: Date.now(), payload }));
    return seq;
  }

  /** The ack or error for a seq, if seen. */
  Reply(seq: number): Seen | undefined {
    return this.Seen.find((s) => (s.type === 'ack' || s.type === 'error') && s.payload.re_seq === seq);
  }

  /** The latest snapshot's room. */
  LastSnapshot(): any {
    return [...this.Seen].reverse().find((s) => s.type === 'state_snapshot')?.payload.room;
  }

  /** Drops the TCP connection without a close frame and stays down (force-quit). */
  Kill(): void {
    this.bStopped = true;
    this.Ws?.terminate();
  }

  Stop(): void {
    this.bStopped = true;
    this.Ws?.close(1000);
  }
}
