/**
 * The HTTP edge every role runs: REST for an orchestrator, WebSocket upgrades for a gateway, both
 * in the single process. Edge rules applied here for every request: Origin allowlist (CSWSH),
 * per-IP token buckets, header/body size caps and timeouts (slowloris), JSON only, no CORS.
 */
import { createServer, type IncomingMessage, type Server, type ServerResponse } from 'node:http';
import type { AddressInfo } from 'node:net';
import type { Duplex } from 'node:stream';
import type { JamConfig } from '../config.ts';
import type { Orchestrator, Outcome } from '../orchestrator/Orchestrator.ts';
import type { Gateway } from '../gateway/Gateway.ts';
import type { ConnectGateway } from '../connect/ConnectGateway.ts';
import type { ConnectWeb } from '../connect/ConnectWeb.ts';
import type { Protocol } from '../protocol/Protocol.ts';
import type { JamMetrics } from '../metrics/Metrics.ts';
import { BucketMap } from '../util/TokenBucket.ts';
import { log } from '../util/log.ts';
import type { DriftReportRequest, ErrorCode } from '../../../../protocol/jam/generated/jam-types.ts';

const STATUS: Record<ErrorCode, number> = {
  bad_request: 400,
  unauthorized: 401,
  forbidden: 403,
  not_found: 404,
  rate_limited: 429,
  queue_full: 409,
  room_full: 409,
  denied: 403,
  unsupported_protocol: 400,
  handshake_failed: 400,
  conflict: 409,
  payload_too_large: 413,
  origin_denied: 403,
  internal: 500,
};

const ID = '[A-Za-z0-9_-]{22}';
const ROUTE_JOIN = new RegExp(`^/v1/join/(${ID})$`);
const ROUTE_ROOM = new RegExp(`^/v1/rooms/(${ID})/(queue|skip|transfer-host|drift|ws)$`);

class HttpError extends Error {
  readonly Code: ErrorCode;
  constructor(code: ErrorCode, message: string) {
    super(message);
    this.Code = code;
  }
}

/** What an edge serves. */
export interface EdgeOptions {
  config: JamConfig;
  protocol: Protocol;
  orchestrator: Orchestrator | null;
  gateway: Gateway | null;
  metrics?: JamMetrics | null;
  /** Unrecorded Connect sockets (ADR-0200); null where Connect isn't served. */
  connect?: ConnectGateway | null;
  /** The phone remote at /connect/ (ADR-0203). */
  connectWeb?: ConnectWeb | null;
  /** Extra readiness condition for /healthz (the Redis connection in the split roles). */
  bReady?: () => boolean;
}

/** A listening edge. */
export interface Edge {
  server: Server;
  port: number;
  close(): Promise<void>;
}

/** Starts the HTTP edge on config.host:config.port. */
export async function startEdge(o: EdgeOptions): Promise<Edge> {
  const { config, protocol, orchestrator, gateway } = o;
  const connect = o.connect ?? null;
  const connectWeb = o.connectWeb ?? null;
  const metrics = o.metrics ?? null;
  const restBuckets = new BucketMap(config.restBucket);
  const createBuckets = new BucketMap(config.createRoomBucket);

  const clientIp = (req: IncomingMessage): string => {
    if (config.trustProxy) {
      const xff = req.headers['x-forwarded-for'];
      const last = (Array.isArray(xff) ? xff.join(',') : xff ?? '').split(',').map((s) => s.trim()).filter(Boolean).pop();
      if (last && last.length <= 64) return last;
    }
    return req.socket.remoteAddress ?? 'unknown';
  };

  /** Requests without Origin are native clients; with one, it must be allowlisted. */
  const originAllowed = (req: IncomingMessage): boolean => {
    const origin = req.headers.origin;
    return origin === undefined || config.allowedOrigins.includes(origin);
  };

  /**
   * Connect (ADR-0200): the phone remote's own origin may also open sockets. It is JAM_CONNECT_ORIGIN
   * in production; without it (local runs), the request's own scheme and Host. No ambient
   * credentials exist on these paths (the group token travels inside hello), so this is defence in
   * depth against cross-site WebSocket hijacking, not the only lock.
   */
  const connectOriginAllowed = (req: IncomingMessage): boolean => {
    const origin = req.headers.origin;
    if (origin === undefined || config.allowedOrigins.includes(origin)) return true;
    if (config.connectWebOrigin) return origin === config.connectWebOrigin;
    const host = req.headers.host;
    if (!host || !/^[A-Za-z0-9.:[\]-]{1,255}$/.test(host)) return false;
    const fwd = config.trustProxy ? String(req.headers['x-forwarded-proto'] ?? '').split(',')[0]!.trim() : '';
    const scheme = fwd === 'https' || fwd === 'http' ? fwd : 'encrypted' in req.socket && (req.socket as { encrypted?: boolean }).encrypted ? 'https' : 'http';
    return origin === `${scheme}://${host}`;
  };
  const isConnectPath = (path: string): boolean => path === '/connect' || path.startsWith('/connect/') || path === '/v1/connect/ws';

  const send = (res: ServerResponse, status: number, body: unknown, extra: Record<string, string> = {}): void => {
    const text = JSON.stringify(body);
    res.writeHead(status, {
      'Content-Type': 'application/json; charset=utf-8',
      'Content-Length': Buffer.byteLength(text),
      'Cache-Control': 'no-store',
      'X-Content-Type-Options': 'nosniff',
      ...extra,
    });
    res.end(text);
  };

  const sendError = (res: ServerResponse, code: ErrorCode, message: string, retryAfterMs?: number, status?: number): void => {
    const error: { code: ErrorCode; message: string; retry_after_ms?: number } = { code, message };
    const extra: Record<string, string> = {};
    if (retryAfterMs !== undefined) {
      error.retry_after_ms = retryAfterMs;
      extra['Retry-After'] = String(Math.ceil(retryAfterMs / 1000));
    }
    send(res, status ?? STATUS[code], { error }, extra);
  };

  const readJson = (req: IncomingMessage): Promise<unknown> =>
    new Promise((resolve, reject) => {
      const type = req.headers['content-type'] ?? '';
      if (!/^application\/json(\s*;\s*charset=utf-8)?$/i.test(type)) {
        reject(new HttpError('bad_request', 'Content-Type must be application/json'));
        return;
      }
      const declared = Number(req.headers['content-length'] ?? '0');
      if (declared > config.maxMessageBytes) {
        reject(new HttpError('payload_too_large', 'body too large'));
        return;
      }
      const chunks: Buffer[] = [];
      let size = 0;
      req.on('data', (chunk: Buffer) => {
        size += chunk.length;
        if (size > config.maxMessageBytes) {
          reject(new HttpError('payload_too_large', 'body too large'));
          req.destroy();
          return;
        }
        chunks.push(chunk);
      });
      req.on('end', () => {
        const text = Buffer.concat(chunks).toString('utf8');
        if (text.trim() === '') return resolve({});
        try {
          resolve(JSON.parse(text));
        } catch {
          reject(new HttpError('bad_request', 'body is not JSON'));
        }
      });
      req.on('error', () => reject(new HttpError('bad_request', 'request aborted')));
    });

  const bearer = (req: IncomingMessage): string => {
    const h = req.headers.authorization ?? '';
    const m = /^Bearer ([A-Za-z0-9_-]{43})$/.exec(h);
    if (!m) throw new HttpError('unauthorized', 'missing or malformed bearer token');
    return m[1]!;
  };

  const validated = (definition: string, body: unknown): void => {
    const r = protocol.ValidateRest(definition, body);
    if (!r.ok) throw new HttpError('bad_request', `invalid body ${r.error}`.slice(0, 200));
  };

  const reply = <T>(res: ServerResponse, status: number, out: Outcome<T>): void => {
    if (out.ok) send(res, status, out.value);
    else sendError(res, out.code, out.message, out.retryAfterMs, out.status);
  };

  const healthy = (): boolean => !(gateway?.IsDraining() ?? false) && (o.bReady ? o.bReady() : true);

  const handle = async (req: IncomingMessage, res: ServerResponse): Promise<void> => {
    const ip = clientIp(req);
    const path = (req.url ?? '/').split('?')[0]!;
    const method = req.method ?? 'GET';
    if (!(isConnectPath(path) ? connectOriginAllowed(req) : originAllowed(req))) return sendError(res, 'origin_denied', 'origin not allowed');
    // Health checks come from the load balancer and the container runtime: not rate limited.
    if (path === '/healthz' && method === 'GET') return healthy() ? send(res, 200, { ok: true }) : send(res, 503, { ok: false });
    const wait = restBuckets.Take(ip);
    if (wait !== 0) return sendError(res, 'rate_limited', 'too many requests', wait);
    // The phone remote (ADR-0203): static files only, from a fixed list.
    if (connectWeb && (path === '/connect' || path.startsWith('/connect/'))) {
      if (path === '/connect') {
        res.writeHead(301, { Location: '/connect/', 'Content-Length': '0' });
        res.end();
        return;
      }
      if (connectWeb.Serve(path.slice('/connect/'.length), method, req.headers['if-none-match'], res)) return;
      return sendError(res, 'not_found', 'no such route');
    }
    // ADR-0190: any role that faces clients signs; without an identity key the route doesn't
    // exist (404, the same answer a server from before it gives).
    if (path === '/v1/server-auth' && config.serverIdentity) {
      if (method !== 'POST') return sendError(res, 'bad_request', 'method not allowed');
      const body = await readJson(req);
      validated('ServerAuthRequest', body);
      return send(res, 200, config.serverIdentity.Prove('rest', '', (body as { nonce: string }).nonce));
    }
    if (!orchestrator) return sendError(res, 'not_found', 'no such route');

    if (path === '/meta' && method === 'GET') return send(res, 200, orchestrator.Meta());
    if (path === '/v1/rooms' && method === 'POST') {
      const w = createBuckets.Take(ip);
      if (w !== 0) return sendError(res, 'rate_limited', 'too many rooms created', w);
      const body = await readJson(req);
      validated('CreateRoomRequest', body);
      return reply(res, 201, await orchestrator.CreateRoom((body as { room_name?: string }).room_name));
    }
    const join = ROUTE_JOIN.exec(path);
    if (join && method === 'GET') return reply(res, 200, await orchestrator.ResolveJoin(join[1]!));
    const room = ROUTE_ROOM.exec(path);
    if (room && method === 'POST' && room[2] !== 'ws') {
      const token = bearer(req);
      const body = await readJson(req);
      const sessionId = room[1]!;
      switch (room[2]) {
        case 'queue':
          validated('AddToQueueRequest', body);
          return reply(res, 201, await orchestrator.AddToQueueRest(sessionId, token, (body as { track: Parameters<Orchestrator['AddToQueueRest']>[2] }).track));
        case 'skip':
          validated('SkipRequest', body);
          return reply(res, 200, await orchestrator.SkipRest(sessionId, token, (body as { from_item_id?: string }).from_item_id));
        case 'transfer-host':
          validated('TransferHostRequest', body);
          return reply(res, 200, await orchestrator.TransferHostRest(sessionId, token, (body as { to_participant_id: string }).to_participant_id));
        case 'drift':
          validated('DriftReportRequest', body);
          return reply(res, 202, await orchestrator.DriftReportRest(sessionId, token, body as DriftReportRequest));
      }
    }
    if (path === '/meta' || path === '/v1/rooms' || join || room) return sendError(res, 'bad_request', 'method not allowed');
    return sendError(res, 'not_found', 'no such route');
  };

  /** A closed set of route names for the metric label (never the raw path). */
  const routeOf = (req: IncomingMessage): string => {
    const path = (req.url ?? '/').split('?')[0]!;
    if (path === '/healthz' || path === '/meta' || path === '/v1/rooms' || path === '/v1/server-auth' || path === '/v1/connect/ws') return path;
    if (path === '/connect' || path.startsWith('/connect/')) return '/connect';
    if (ROUTE_JOIN.test(path)) return '/v1/join';
    const m = ROUTE_ROOM.exec(path);
    return m ? `/v1/rooms/${m[2]}` : 'other';
  };

  const server = createServer(
    {
      maxHeaderSize: 8192,
      headersTimeout: config.headersTimeoutMs,
      requestTimeout: config.requestTimeoutMs,
      keepAliveTimeout: 5000,
      connectionsCheckingInterval: Math.min(1000, config.headersTimeoutMs),
    },
    (req, res) => {
      if (metrics) res.on('finish', () => metrics.RestRequests.inc({ route: routeOf(req), status: String(res.statusCode) }));
      handle(req, res).catch((e: unknown) => {
        if (res.headersSent) return res.destroy();
        if (e instanceof HttpError) return sendError(res, e.Code, e.message);
        log('error', 'http.unhandled', { err: String(e).slice(0, 200) });
        sendError(res, 'internal', 'internal error');
      });
    },
  );
  server.maxHeadersCount = 64;
  server.maxRequestsPerSocket = 100;

  server.on('upgrade', (req: IncomingMessage, socket: Duplex, head: Buffer) => {
    const refuse = (status: string): void => {
      socket.end(`HTTP/1.1 ${status}\r\nConnection: close\r\nContent-Length: 0\r\n\r\n`);
    };
    socket.on('error', () => socket.destroy());
    const path = (req.url ?? '/').split('?')[0]!;
    if (path === '/v1/connect/ws') {
      if (!connect || req.method !== 'GET') return refuse('404 Not Found');
      if (!connectOriginAllowed(req)) return refuse('403 Forbidden');
      if (restBuckets.Take(clientIp(req)) !== 0) return refuse('429 Too Many Requests');
      connect.HandleUpgrade(req, socket, head, clientIp(req));
      return;
    }
    const m = ROUTE_ROOM.exec(path);
    if (!gateway || !m || m[2] !== 'ws' || req.method !== 'GET') return refuse('404 Not Found');
    if (!originAllowed(req)) return refuse('403 Forbidden');
    const ip = clientIp(req);
    if (restBuckets.Take(ip) !== 0) return refuse('429 Too Many Requests');
    gateway.HandleUpgrade(req, socket, head, m[1]!, ip);
  });
  server.on('clientError', (err: NodeJS.ErrnoException, socket) => {
    const status = err.code === 'HPE_HEADER_OVERFLOW' ? '431 Request Header Fields Too Large' : err.code === 'ERR_HTTP_REQUEST_TIMEOUT' ? '408 Request Timeout' : '400 Bad Request';
    if (socket.writable) socket.end(`HTTP/1.1 ${status}\r\nConnection: close\r\nContent-Length: 0\r\n\r\n`);
    else socket.destroy();
  });

  await new Promise<void>((resolve, reject) => {
    server.once('error', reject);
    server.listen(config.port, config.host, () => resolve());
  });
  const port = (server.address() as AddressInfo).port;
  log('info', 'server.listening', { host: config.host, port, rest: orchestrator !== null, ws: gateway !== null });
  return {
    server,
    port,
    close: async () => {
      await closeServer(server);
    },
  };
}

/**
 * Stops listening first, then drops the open connections (the order the Node docs give): the other
 * way round, a connection accepted between the two calls would keep close() waiting until it ends.
 */
function closeServer(server: Server): Promise<void> {
  const closed = new Promise<void>((resolve) => server.close(() => resolve()));
  server.closeAllConnections();
  return closed;
}

/**
 * The internal metrics listener (11.6.1): GET /metrics only, on its own port, bound to the
 * private network. Never routed by the public load balancer.
 */
export async function startMetricsServer(metrics: JamMetrics, host: string, port: number): Promise<{ port: number; close(): Promise<void> }> {
  const server = createServer((req, res) => {
    if ((req.url ?? '').split('?')[0] !== '/metrics' || req.method !== 'GET') {
      res.writeHead(404, { 'Content-Length': 0 });
      res.end();
      return;
    }
    metrics.Text().then(
      ({ contentType, body }) => {
        res.writeHead(200, { 'Content-Type': contentType, 'Cache-Control': 'no-store' });
        res.end(body);
      },
      () => {
        res.writeHead(500, { 'Content-Length': 0 });
        res.end();
      },
    );
  });
  server.headersTimeout = 5000;
  server.requestTimeout = 10000;
  await new Promise<void>((resolve, reject) => {
    server.once('error', reject);
    server.listen(port, host, () => resolve());
  });
  return {
    port: (server.address() as AddressInfo).port,
    close: async () => {
      await closeServer(server);
    },
  };
}
