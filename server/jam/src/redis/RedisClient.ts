/**
 * A small Redis connection (RESP2 over TCP) built for fail-fast behaviour (11.4.1, ADR-0092):
 *
 * - **No offline queue.** A command sent while the connection is down rejects at once with
 *   RedisDownError; the caller decides (buffer locally, serve stale, fail the command).
 * - **Per-command timeout.** A reply that doesn't arrive in time rejects with RedisTimeoutError
 *   and the socket is dropped, because replies after a timeout can no longer be matched.
 * - **Reconnect** with capped, jittered backoff; AUTH (ACL user + password), SELECT and
 *   CLIENT SETNAME on every connect; subscriptions are restored.
 * - **Sentinel discovery** (optional): the primary's address is asked from the sentinels before
 *   every connect, and ROLE must say "master", so a failover is followed automatically.
 *
 * Commands on one connection are pipelined and answered in order, which is what gives the Bus its
 * per-channel ordering (ADR-0066).
 */
import { connect, type Socket } from 'node:net';
import { EventEmitter } from 'node:events';
import { readFile } from 'node:fs/promises';
import { encodeCommand, RespError, RespParser, type RespArg, type RespValue } from './Resp.ts';
import { log } from '../util/log.ts';

/** Where and how to connect. Passwords come from the environment or secret files, never the URL in logs. */
export interface RedisOptions {
  host: string;
  port: number;
  username?: string;
  password?: string;
  db?: number;
  /** Sentinels to ask for the primary of masterName (overrides host/port). */
  sentinels?: Array<{ host: string; port: number }>;
  masterName?: string;
  sentinelUsername?: string;
  sentinelPassword?: string;
  /** Client name for CLIENT LIST (role and instance id). */
  name: string;
  connectTimeoutMs?: number;
  commandTimeoutMs?: number;
}

/** The connection is down; nothing was sent. */
export class RedisDownError extends Error {
  constructor() {
    super('redis is not connected');
  }
}

/** No reply within the command timeout; the connection was dropped. */
export class RedisTimeoutError extends Error {
  constructor() {
    super('redis command timed out');
  }
}

/** An error reply from the server. */
export class RedisReplyError extends Error {}

interface Pending {
  resolve: (v: RespValue) => void;
  reject: (e: Error) => void;
  timer: NodeJS.Timeout | null;
}

/** Reads a password from NAME or the file at NAME_FILE (Docker/Kubernetes secrets). */
export async function secretFromEnv(name: string): Promise<string | undefined> {
  const file = process.env[`${name}_FILE`];
  if (file) return (await readFile(file, 'utf8')).trim();
  const v = process.env[name];
  return v === undefined || v === '' ? undefined : v;
}

/** One Redis connection. Use one for commands and a separate one in subscriber mode. */
export class RedisConnection extends EventEmitter {
  readonly Options: RedisOptions;
  private Sock: Socket | null = null;
  private Parser = new RespParser();
  private readonly Pending: Pending[] = [];
  private bReady = false;
  private bClosed = false;
  private Attempt = 0;
  private ReconnectTimer: NodeJS.Timeout | null = null;
  /** Subscriber mode: channels to restore after a reconnect. */
  private readonly Channels = new Set<string>();
  private bSubscriber = false;

  constructor(options: RedisOptions) {
    super();
    this.Options = options;
    this.setMaxListeners(50);
  }

  /** True while connected, authenticated and usable. */
  get Ready(): boolean {
    return this.bReady;
  }

  /** Connects in the background; resolves on the first ready or rejects after timeoutMs. */
  Open(timeoutMs = 10000): Promise<void> {
    this.bClosed = false;
    this.Connect();
    if (this.bReady) return Promise.resolve();
    return new Promise((resolve, reject) => {
      const t = setTimeout(() => {
        this.off('ready', onReady);
        reject(new Error(`redis ${this.Options.name}: not ready after ${timeoutMs} ms`));
      }, timeoutMs);
      const onReady = (): void => {
        clearTimeout(t);
        resolve();
      };
      this.once('ready', onReady);
    });
  }

  /** Closes for good. */
  Close(): void {
    this.bClosed = true;
    if (this.ReconnectTimer) clearTimeout(this.ReconnectTimer);
    this.Drop(new RedisDownError());
  }

  /** Sends one command. Rejects immediately when down (no offline queue). */
  Command(args: readonly RespArg[]): Promise<RespValue> {
    if (!this.bReady || !this.Sock) return Promise.reject(new RedisDownError());
    return this.Send(args);
  }

  /** Sends several commands in one write; resolves with every reply (errors as RespError values). */
  async Pipeline(commands: ReadonlyArray<readonly RespArg[]>): Promise<RespValue[]> {
    if (!this.bReady || !this.Sock) throw new RedisDownError();
    const buf = Buffer.concat(commands.map((c) => encodeCommand(c)));
    const promises = commands.map(() => this.Expect(true));
    this.Sock.write(buf);
    return Promise.all(promises);
  }

  /** MULTI ... EXEC in one round trip; resolves with EXEC's replies. */
  async Transaction(commands: ReadonlyArray<readonly RespArg[]>): Promise<RespValue[]> {
    const replies = await this.Pipeline([['MULTI'], ...commands, ['EXEC']]);
    const exec = replies[replies.length - 1];
    if (exec instanceof RespError) throw new RedisReplyError(exec.Message);
    for (const r of replies.slice(0, -1)) if (r instanceof RespError) throw new RedisReplyError(r.Message);
    if (!Array.isArray(exec)) throw new RedisReplyError('transaction aborted');
    for (const r of exec) if (r instanceof RespError) throw new RedisReplyError(r.Message);
    return exec;
  }

  /** Subscriber mode: subscribes and resolves once the server confirmed. */
  async Subscribe(channel: string): Promise<void> {
    this.bSubscriber = true;
    if (this.Channels.has(channel)) return;
    this.Channels.add(channel);
    if (!this.bReady) throw new RedisDownError();
    try {
      await this.Send(['SUBSCRIBE', channel]);
    } catch (e) {
      // Stays in the set: it is restored on the next connect.
      throw e;
    }
  }

  /** Subscriber mode: unsubscribes (fire and forget). */
  Unsubscribe(channel: string): void {
    if (!this.Channels.delete(channel)) return;
    if (this.bReady) this.Send(['UNSUBSCRIBE', channel]).catch(() => undefined);
  }

  private Send(args: readonly RespArg[], bTimeout = true): Promise<RespValue> {
    const p = this.Expect(false, bTimeout);
    this.Sock!.write(encodeCommand(args));
    return p;
  }

  /** Registers the next reply slot. bRaw keeps error replies as values (pipelines). */
  private Expect(bRaw: boolean, bTimeout = true): Promise<RespValue> {
    return new Promise((resolve, reject) => {
      const entry: Pending = {
        resolve: (v) => (!bRaw && v instanceof RespError ? reject(new RedisReplyError(v.Message)) : resolve(v)),
        reject,
        timer: null,
      };
      const ms = this.Options.commandTimeoutMs ?? 500;
      if (bTimeout && ms > 0) {
        entry.timer = setTimeout(() => {
          // Timers run before the poll phase: under event-loop lag the reply may already sit in
          // the socket unread. Decide after the poll phase (setImmediate), so only a reply that
          // truly hasn't arrived counts as a timeout (a false timeout dropped healthy connections
          // and cascaded at 10k sockets in the load test).
          setImmediate(() => {
            if (!this.Pending.includes(entry)) return;
            this.emit('timeout');
            this.Drop(new RedisTimeoutError());
          });
        }, ms);
        entry.timer.unref();
      }
      this.Pending.push(entry);
    });
  }

  private async Resolve(): Promise<{ host: string; port: number }> {
    const o = this.Options;
    if (!o.sentinels || o.sentinels.length === 0 || !o.masterName) return { host: o.host, port: o.port };
    for (const s of o.sentinels) {
      const probe = new RedisConnection({ host: s.host, port: s.port, name: `${o.name}-sentinel`, connectTimeoutMs: 1000, commandTimeoutMs: 1000, ...(o.sentinelUsername ? { username: o.sentinelUsername } : {}), ...(o.sentinelPassword ? { password: o.sentinelPassword } : {}) });
      try {
        await probe.Open(1500);
        const r = await probe.Command(['SENTINEL', 'get-master-addr-by-name', o.masterName]);
        if (Array.isArray(r) && typeof r[0] === 'string' && typeof r[1] === 'string') return { host: r[0], port: Number(r[1]) };
      } catch {
        // try the next sentinel
      } finally {
        probe.Close();
      }
    }
    throw new Error('no sentinel knows the primary');
  }

  private Connect(): void {
    if (this.Sock || this.bClosed) return;
    void this.ConnectAsync();
  }

  private async ConnectAsync(): Promise<void> {
    let addr: { host: string; port: number };
    try {
      addr = await this.Resolve();
    } catch (e) {
      this.ScheduleReconnect(String(e));
      return;
    }
    if (this.bClosed || this.Sock) return;
    const sock = connect({ host: addr.host, port: addr.port, noDelay: true });
    this.Sock = sock;
    this.Parser = new RespParser();
    sock.setKeepAlive(true, 5000);
    const connectTimer = setTimeout(() => sock.destroy(new Error('connect timeout')), this.Options.connectTimeoutMs ?? 2000);
    sock.on('data', (chunk: Buffer) => this.OnData(chunk));
    sock.on('error', () => undefined);
    sock.on('close', () => {
      clearTimeout(connectTimer);
      if (this.Sock === sock) {
        this.Sock = null;
        this.Drop(new RedisDownError());
        this.ScheduleReconnect('closed');
      }
    });
    sock.on('connect', () => {
      clearTimeout(connectTimer);
      void this.Handshake(sock);
    });
  }

  private async Handshake(sock: Socket): Promise<void> {
    const o = this.Options;
    try {
      if (o.password !== undefined) await this.Send(o.username ? ['AUTH', o.username, o.password] : ['AUTH', o.password]);
      if (!o.sentinels || o.sentinels.length === 0 || !o.masterName) {
        // Plain connection.
      } else {
        const role = await this.Send(['ROLE']);
        if (!Array.isArray(role) || role[0] !== 'master') throw new Error('not the primary yet');
      }
      if (o.db !== undefined && o.db !== 0) await this.Send(['SELECT', o.db]);
      if (!this.bSubscriber || this.Channels.size === 0) await this.Send(['CLIENT', 'SETNAME', o.name.replace(/[^A-Za-z0-9_.-]/g, '_')]);
      for (const ch of this.Channels) await this.Send(['SUBSCRIBE', ch]);
    } catch (e) {
      log('warn', 'redis.handshake_failed', { conn: o.name, err: String(e).slice(0, 120) });
      sock.destroy();
      return;
    }
    if (this.Sock !== sock) return;
    this.Attempt = 0;
    this.bReady = true;
    log('info', 'redis.ready', { conn: o.name });
    this.emit('ready');
  }

  private OnData(chunk: Buffer): void {
    let values: RespValue[];
    try {
      values = this.Parser.Feed(chunk);
    } catch (e) {
      log('error', 'redis.protocol_error', { conn: this.Options.name, err: String(e).slice(0, 120) });
      this.Sock?.destroy();
      return;
    }
    for (const v of values) {
      // Subscriber mode: pushed messages are arrays starting with "message".
      if (this.bSubscriber && Array.isArray(v) && v[0] === 'message' && typeof v[1] === 'string' && typeof v[2] === 'string') {
        this.emit('message', v[1], v[2]);
        continue;
      }
      const p = this.Pending.shift();
      if (!p) continue;
      if (p.timer) clearTimeout(p.timer);
      p.resolve(v);
    }
  }

  /** Fails every pending command and marks the connection down. */
  private Drop(err: Error): void {
    const wasReady = this.bReady;
    this.bReady = false;
    const pending = this.Pending.splice(0);
    for (const p of pending) {
      if (p.timer) clearTimeout(p.timer);
      p.reject(err);
    }
    const s = this.Sock;
    this.Sock = null;
    s?.destroy();
    if (wasReady) {
      if (!this.bClosed) log('warn', 'redis.down', { conn: this.Options.name, err: err.message });
      this.emit('down');
    }
    if (!this.bClosed && s) this.ScheduleReconnect(err.message);
  }

  private ScheduleReconnect(why: string): void {
    if (this.bClosed || this.ReconnectTimer || this.Sock) return;
    const delay = Math.min(1000, 50 * 2 ** this.Attempt++) * (0.75 + Math.random() * 0.5);
    if (this.Attempt === 1 || this.Attempt % 20 === 0) log('debug', 'redis.reconnecting', { conn: this.Options.name, why: why.slice(0, 80), attempt: this.Attempt });
    this.ReconnectTimer = setTimeout(() => {
      this.ReconnectTimer = null;
      this.Connect();
    }, delay);
    this.ReconnectTimer.unref();
  }
}

/** Parses "host:port,host:port". */
export function parseHostList(text: string): Array<{ host: string; port: number }> {
  return text.split(',').map((s) => s.trim()).filter(Boolean).map((s) => {
    const i = s.lastIndexOf(':');
    const port = Number(s.slice(i + 1));
    if (i <= 0 || !Number.isInteger(port) || port < 1 || port > 65535) throw new Error(`bad host:port "${s}"`);
    return { host: s.slice(0, i), port };
  });
}

/** Connection options from JAM_REDIS_* environment variables (see JAM_OPERATIONS.md). */
export async function redisOptionsFromEnv(name: string): Promise<RedisOptions> {
  const o: RedisOptions = {
    host: process.env['JAM_REDIS_HOST'] || '127.0.0.1',
    port: Number(process.env['JAM_REDIS_PORT'] || 6379),
    name,
    commandTimeoutMs: Number(process.env['JAM_REDIS_COMMAND_TIMEOUT_MS'] || 500),
    connectTimeoutMs: 2000,
  };
  const user = process.env['JAM_REDIS_USERNAME'];
  if (user) o.username = user;
  const pass = await secretFromEnv('JAM_REDIS_PASSWORD');
  if (pass !== undefined) o.password = pass;
  const db = process.env['JAM_REDIS_DB'];
  if (db) o.db = Number(db);
  const sentinels = process.env['JAM_REDIS_SENTINELS'];
  if (sentinels) {
    o.sentinels = parseHostList(sentinels);
    o.masterName = process.env['JAM_REDIS_MASTER_NAME'] || 'jam';
    const su = process.env['JAM_REDIS_SENTINEL_USERNAME'];
    if (su) o.sentinelUsername = su;
    const sp = await secretFromEnv('JAM_REDIS_SENTINEL_PASSWORD');
    if (sp !== undefined) o.sentinelPassword = sp;
  }
  return o;
}
