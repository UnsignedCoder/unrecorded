/**
 * One load-test worker thread (11.8): runs the clients of its rooms over real WebSockets with real
 * Ed25519 keys, behaving like people in a Jam (the host pulses every second, skips now and then and
 * keeps the queue topped up; guests react, chat, add tracks and report drift), and measures what
 * the SLOs need. Results go back to harness.ts as fixed-resolution histograms and counters.
 */
import { parentPort, workerData } from 'node:worker_threads';
import { generateKeyPairSync, sign, type KeyObject } from 'node:crypto';
import { request } from 'node:http';
import WebSocket from 'ws';

/** What the harness hands each worker. */
export interface WorkerInput {
  url: string;
  rooms: Array<{ session_id: string; join_token: string; host_token: string }>;
  clientsPerRoom: number;
  /** Global position of this worker's first room and the total, for staggering joins. */
  roomOffset: number;
  roomsTotal: number;
  rampMs: number;
  steadyMs: number;
  startAt: number;
  rates: { reactionEveryMs: number; chatEveryMs: number; queueAddEveryMs: number; skipEveryMs: number; driftReportEveryMs: number; driftReporterShare: number };
}

/** Millisecond histogram 0..9999 plus an overflow slot. */
export class MsHist {
  readonly Counts = new Uint32Array(10001);
  N = 0;
  Add(ms: number): void {
    const i = ms < 0 ? 0 : ms >= 10000 ? 10000 : Math.floor(ms);
    this.Counts[i]!++;
    this.N++;
  }
}

/** Counters a worker reports. */
export interface WorkerStats {
  clients: number;
  joined: number;
  joinFailures: number;
  unexpectedCloses: number;
  /** Clients that lost their socket at least once (an episode starts at the first close). */
  droppedClients: number;
  /** Episodes that ended with a fresh state_snapshot. */
  recoveredClients: number;
  /** Clients with an open, joined socket when the run stopped. */
  connectedAtEnd: number;
  reconnects: number;
  clientsWithGap: number;
  gaps: number;
  transitions: number;
  transitionsOnTime: number;
  commandsSent: number;
  acks: number;
  errors: Record<string, number>;
  internalErrors: number;
  framesIn: number;
  driftReports: number;
  driftReportFailures: number;
  hist: Record<string, number[]>;
}

const input = workerData as WorkerInput;
const hists = { snapshot_ms: new MsHist(), pulse_ms: new MsHist(), chat_ms: new MsHist(), ack_ms: new MsHist(), reconnect_ms: new MsHist(), transition_margin_ms: new MsHist(), drift_ms: new MsHist() };
const stats: Omit<WorkerStats, 'hist'> = {
  clients: 0, joined: 0, joinFailures: 0, unexpectedCloses: 0, droppedClients: 0, recoveredClients: 0, connectedAtEnd: 0, reconnects: 0, clientsWithGap: 0, gaps: 0, transitions: 0, transitionsOnTime: 0,
  commandsSent: 0, acks: 0, errors: {}, internalErrors: 0, framesIn: 0, driftReports: 0, driftReportFailures: 0,
};
let bStopping = false;
const wsBase = input.url.replace(/^http/, 'ws');
const httpUrl = new URL(input.url);
const VIDEO = 'abcdefghijklmnopqrstuvwxyz';

function videoId(n: number): string {
  let s = '';
  let x = n;
  for (let i = 0; i < 11; i++) {
    s += VIDEO[x % 26];
    x = Math.floor(x / 26) + 7 * i;
  }
  return s;
}

/** Exponential-ish random delay around mean (so clients don't move in lockstep). */
function jitter(mean: number): number {
  return Math.max(50, -Math.log(1 - Math.random()) * mean);
}

/** One participant. */
class Client {
  readonly Room: WorkerInput['rooms'][number];
  readonly bHost: boolean;
  readonly Index: number;
  private readonly PublicKey: string;
  private readonly PrivateKey: KeyObject;
  private Ws: WebSocket | null = null;
  private Seq = 0;
  private LastSeq = -1;
  private bGap = false;
  private bJoinedOnce = false;
  private HelloAt = 0;
  private ClosedAt = 0;
  private Attempts = 0;
  private readonly Pending = new Map<number, number>();
  private Timers: NodeJS.Timeout[] = [];
  private QueueLen = 0;
  private Now: { item_id: string; at: number; pos: number; status: string; duration: number } | null = null;
  private LastPulse: { pos: number; at: number } | null = null;
  ParticipantToken = '';
  private NextTrack = 0;
  HostToken: string;

  constructor(room: WorkerInput['rooms'][number], bHost: boolean, index: number) {
    this.Room = room;
    this.bHost = bHost;
    this.Index = index;
    this.HostToken = room.host_token;
    const kp = generateKeyPairSync('ed25519');
    this.PublicKey = (kp.publicKey.export({ format: 'jwk' }) as { x: string }).x;
    this.PrivateKey = kp.privateKey;
    stats.clients++;
  }

  Connect(): void {
    if (bStopping) return;
    const ws = new WebSocket(`${wsBase}/v1/rooms/${this.Room.session_id}/ws`, { perMessageDeflate: false, handshakeTimeout: 10000 });
    this.Ws = ws;
    ws.on('message', (d) => this.OnMessage(d.toString()));
    ws.on('close', (code) => this.OnClose(code));
    ws.on('error', () => undefined);
  }

  private Send(type: string, payload: unknown, bTrack = false): number {
    const seq = ++this.Seq;
    if (this.Ws?.readyState !== WebSocket.OPEN) return seq;
    this.Ws.send(JSON.stringify({ type, seq, ts: Date.now(), payload }));
    stats.commandsSent++;
    if (bTrack) this.Pending.set(seq, performance.now());
    return seq;
  }

  private OnMessage(text: string): void {
    stats.framesIn++;
    const m = JSON.parse(text) as { type: string; seq: number; payload: Record<string, any> };
    const now = Date.now();
    if (m.type === 'state_snapshot') {
      if (this.HelloAt > 0) {
        hists.snapshot_ms.Add(performance.now() - this.HelloAt);
        this.HelloAt = 0;
        if (!this.bJoinedOnce) {
          this.bJoinedOnce = true;
          stats.joined++;
          this.StartBehaviour();
        } else if (this.ClosedAt > 0) {
          hists.reconnect_ms.Add(performance.now() - this.ClosedAt);
          stats.recoveredClients++;
          this.ClosedAt = 0;
          this.Attempts = 0;
        }
      }
      this.LastSeq = m.seq;
      this.ApplySnapshot(m.payload['room']);
      return;
    }
    if (this.LastSeq >= 0) {
      if (m.seq > this.LastSeq + 1) {
        stats.gaps++;
        if (!this.bGap) {
          this.bGap = true;
          stats.clientsWithGap++;
        }
        this.Send('resync', {});
      }
      if (m.seq > this.LastSeq) this.LastSeq = m.seq;
    }
    switch (m.type) {
      case 'challenge': {
        const nonce = m.payload['nonce'] as string;
        const data = Buffer.from(`unrecorded-jam-v1\nhello\n${this.Room.session_id}\n${nonce}\n${this.PublicKey}`, 'utf8');
        const hello: Record<string, unknown> = { protocol: 1, join_token: this.Room.join_token, public_key: this.PublicKey, signature: sign(null, data, this.PrivateKey).toString('base64url'), display_name: this.bHost ? 'LT Host' : `LT Guest ${this.Index}` };
        if (this.bHost && !this.bJoinedOnce) hello['host_token'] = this.HostToken;
        this.HelloAt = performance.now();
        this.Send('hello', hello);
        return;
      }
      case 'welcome':
        this.ParticipantToken = m.payload['participant_token'];
        return;
      case 'host_granted':
        this.HostToken = m.payload['host_token'];
        return;
      case 'playhead': {
        hists.pulse_ms.Add(now - (m.payload['sampled_at_server_ms'] as number));
        this.LastPulse = { pos: m.payload['pos_ms'] + (now - m.payload['sampled_at_server_ms']), at: now };
        if (this.Now && this.Now.item_id === m.payload['item_id'] && this.Now.status === 'playing') {
          const mine = this.Now.pos + (now - this.Now.at);
          hists.drift_ms.Add(Math.abs(mine - this.LastPulse.pos));
        }
        return;
      }
      case 'chat_message': {
        const t = String(m.payload['message']?.text ?? '');
        if (t.startsWith('lt:')) hists.chat_ms.Add(now - Number(t.slice(3)));
        return;
      }
      case 'state_delta': {
        const p = m.payload;
        if (p['op'] === 'queue_add') this.QueueLen++;
        else if (p['op'] === 'queue_remove') this.QueueLen = Math.max(0, this.QueueLen - 1);
        else if (p['op'] === 'now_playing') {
          const np = p['now_playing'];
          const pb = p['playback'];
          this.Now = np ? { item_id: np.item_id, at: pb.at_server_ms, pos: pb.pos_ms, status: pb.status, duration: np.track.duration_ms } : null;
          if (!this.bHost && np) {
            stats.transitions++;
            const margin = pb.at_server_ms - now;
            hists.transition_margin_ms.Add(Math.max(0, margin));
            if (margin > 0) stats.transitionsOnTime++;
          }
        } else if (p['op'] === 'playback' && this.Now) {
          this.Now.at = p['playback'].at_server_ms;
          this.Now.pos = p['playback'].pos_ms;
          this.Now.status = p['playback'].status;
        }
        return;
      }
      case 'ack':
      case 'error': {
        const t0 = this.Pending.get(m.payload['re_seq']);
        if (m.type === 'ack') stats.acks++;
        else {
          const code = String(m.payload['code']);
          stats.errors[code] = (stats.errors[code] ?? 0) + 1;
          if (code === 'internal') stats.internalErrors++;
        }
        if (t0 !== undefined) {
          if (m.type === 'ack') hists.ack_ms.Add(performance.now() - t0);
          this.Pending.delete(m.payload['re_seq']);
        }
        return;
      }
    }
  }

  private ApplySnapshot(room: Record<string, any>): void {
    this.QueueLen = room['queue'].length;
    const np = room['now_playing'];
    const pb = room['playback'];
    this.Now = np ? { item_id: np.item_id, at: pb.at_server_ms, pos: pb.pos_ms, status: pb.status, duration: np.track.duration_ms } : null;
  }

  private Every(meanMs: number, fn: () => void): void {
    const tick = (): void => {
      if (bStopping) return;
      fn();
      const t = setTimeout(tick, jitter(meanMs));
      this.Timers.push(t);
      if (this.Timers.length > 16) this.Timers.splice(0, this.Timers.length - 8);
    };
    this.Timers.push(setTimeout(tick, jitter(meanMs)));
  }

  private Track(): Record<string, unknown> {
    const n = this.Index * 1000 + this.NextTrack++;
    return { video_id: videoId(n), title: `Load test track ${n}`, artist: 'Harness', duration_ms: 200000 };
  }

  private StartBehaviour(): void {
    const r = input.rates;
    if (this.bHost) {
      for (let i = 0; i < 8; i++) this.Send('queue_add', { track: this.Track() }, true);
      setTimeout(() => this.Send('playback', { action: 'play' }, true), 500);
      const pulse = setInterval(() => {
        if (bStopping || !this.Now || this.Now.status !== 'playing') return;
        const now = Date.now();
        if (now < this.Now.at) return;
        this.Send('playhead', { item_id: this.Now.item_id, pos_ms: Math.min(this.Now.duration, this.Now.pos + (now - this.Now.at)), sampled_at_server_ms: now, playing: true });
      }, 1000);
      this.Timers.push(pulse);
      this.Every(r.skipEveryMs, () => {
        if (this.Now) this.Send('playback', { action: 'skip', from_item_id: this.Now.item_id }, true);
      });
      this.Every(2500, () => {
        if (this.QueueLen < 12) this.Send('queue_add', { track: this.Track() }, true);
      });
    } else {
      this.Every(r.reactionEveryMs, () => this.Send('reaction', { emoji: ['🔥', '❤️', '🎉', '👏'][Math.floor(Math.random() * 4)] }));
      this.Every(r.chatEveryMs, () => this.Send('chat', { text: `lt:${Date.now()}` }, true));
      this.Every(r.queueAddEveryMs, () => {
        if (this.QueueLen < 150) this.Send('queue_add', { track: this.Track() }, true);
      });
      if (Math.random() < r.driftReporterShare) this.Every(r.driftReportEveryMs, () => this.ReportDrift());
    }
  }

  private ReportDrift(): void {
    if (!this.Now || !this.LastPulse || !this.ParticipantToken) return;
    const now = Date.now();
    const mine = this.Now.pos + (now - this.Now.at);
    const host = this.LastPulse.pos + (now - this.LastPulse.at);
    const body = JSON.stringify({ samples: [{ item_id: this.Now.item_id, drift_ms: Math.max(-600000, Math.min(600000, Math.round(mine - host))), sampled_at_server_ms: now }] });
    const req = request({ host: httpUrl.hostname, port: httpUrl.port, method: 'POST', path: `/v1/rooms/${this.Room.session_id}/drift`, agent: false, headers: { 'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(body), Authorization: `Bearer ${this.ParticipantToken}` } }, (res) => {
      res.resume();
      if (res.statusCode === 202) stats.driftReports++;
      else stats.driftReportFailures++;
    });
    req.on('error', () => stats.driftReportFailures++);
    req.end(body);
  }

  private OnClose(code: number): void {
    this.Ws = null;
    if (bStopping) return;
    if (!this.bJoinedOnce && this.Attempts === 0) stats.joinFailures++;
    stats.unexpectedCloses++;
    if (this.ClosedAt === 0 && this.bJoinedOnce) {
      this.ClosedAt = performance.now();
      stats.droppedClients++;
    }
    this.LastSeq = -1;
    // Reconnect with backoff, same key: the server treats it as the same participant (FR-09).
    const delay = Math.min(5000, 250 * 2 ** this.Attempts++) * (0.5 + Math.random());
    setTimeout(() => {
      stats.reconnects++;
      this.Connect();
    }, delay);
    void code;
  }

  Stop(): void {
    if (this.Ws?.readyState === WebSocket.OPEN && this.LastSeq >= 0) stats.connectedAtEnd++;
    for (const t of this.Timers) clearTimeout(t);
    this.Ws?.close(1000);
  }

}

const clients: Client[] = [];
const start = input.startAt;
for (let r = 0; r < input.rooms.length; r++) {
  for (let k = 0; k < input.clientsPerRoom; k++) {
    const c = new Client(input.rooms[r]!, k === 0, (input.roomOffset + r) * input.clientsPerRoom + k);
    clients.push(c);
    // Round k of every room joins together, spread over the ramp: rooms fill in parallel.
    const order = k * input.roomsTotal + input.roomOffset + r;
    const at = start + (order / (input.roomsTotal * input.clientsPerRoom)) * input.rampMs;
    setTimeout(() => c.Connect(), Math.max(0, at - Date.now()));
  }
}

setTimeout(() => {
  bStopping = true;
  for (const c of clients) c.Stop();
  setTimeout(() => {
    const hist: Record<string, number[]> = {};
    for (const [k, h] of Object.entries(hists)) hist[k] = Array.from(h.Counts);
    parentPort!.postMessage({ ...stats, hist } satisfies WorkerStats);
  }, 1500);
}, Math.max(0, start + input.rampMs + input.steadyMs - Date.now()));
