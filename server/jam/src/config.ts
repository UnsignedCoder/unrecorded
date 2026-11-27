/**
 * Server configuration. Every limit the FRs and doc §13 name lives here, so tests can shrink the
 * timers (grace, idle expiry) without touching the logic.
 */

/** All tunables of one server instance. */
export interface JamConfig {
  /** Interface to bind. 127.0.0.1 by default; 0.0.0.0 inside the container. */
  host: string;
  /** TCP port; 0 picks an ephemeral port (tests). */
  port: number;
  /** Origins allowed to open a socket or call REST. Requests without Origin (native clients) pass. */
  allowedOrigins: string[];
  /** Trust X-Forwarded-For from a reverse proxy for per-IP limits. Off unless behind one. */
  trustProxy: boolean;
  /** FR-09: how long a disconnected host keeps the seat. */
  failoverGraceMs: number;
  /** FR-10: a room with no accepted command for this long is closed. */
  idleTtlMs: number;
  /** How often the idle sweeper runs. */
  sweepIntervalMs: number;
  /** Lead time for play, seek and skip starts (the transition handshake, at least 500 ms). */
  transitionLeadMs: number;
  /** HTTP: all request headers must arrive within this (slowloris). */
  headersTimeoutMs: number;
  /** HTTP: the whole request must arrive within this (slow bodies). */
  requestTimeoutMs: number;
  /** The client must answer the challenge within this. */
  handshakeTimeoutMs: number;
  /** WebSocket ping interval; a socket that misses one full interval is terminated. */
  heartbeatIntervalMs: number;
  /** Reaction aggregation window for reaction_burst. */
  reactionWindowMs: number;
  /** FR-13. */
  queueMax: number;
  /** FR-08 backfill. */
  chatBackfill: number;
  chatMaxChars: number;
  participantsMax: number;
  /** Largest accepted WebSocket frame and REST body. */
  maxMessageBytes: number;
  /** A socket whose unsent buffer exceeds this is a slow reader and gets terminated. */
  maxBufferedBytes: number;
  maxConnectionsPerIp: number;
  maxConnectionsTotal: number;
  maxRooms: number;
  /** Token buckets: [burst, per second]. */
  reactionBucket: [number, number];
  chatBucket: [number, number];
  queueBucket: [number, number];
  playheadBucket: [number, number];
  pingBucket: [number, number];
  /** Every frame on one socket, before parsing (flood guard). Exceeding it closes the socket. */
  frameBucket: [number, number];
  /** Room creation per IP. */
  createRoomBucket: [number, number];
  /** REST requests per IP. */
  restBucket: [number, number];
  /** Validate every outgoing frame against the schemas (tests and debug). */
  validateOutgoing: boolean;
  serverVersion: string;
}

/** Production defaults. */
export function defaultConfig(): JamConfig {
  return {
    host: '127.0.0.1',
    port: 8787,
    allowedOrigins: [],
    trustProxy: false,
    failoverGraceMs: 5000,
    idleTtlMs: 24 * 60 * 60 * 1000,
    sweepIntervalMs: 60 * 1000,
    transitionLeadMs: 750,
    headersTimeoutMs: 10000,
    requestTimeoutMs: 15000,
    handshakeTimeoutMs: 10000,
    heartbeatIntervalMs: 15000,
    reactionWindowMs: 250,
    queueMax: 200,
    chatBackfill: 50,
    chatMaxChars: 500,
    participantsMax: 50,
    maxMessageBytes: 16 * 1024,
    maxBufferedBytes: 1024 * 1024,
    maxConnectionsPerIp: 20,
    maxConnectionsTotal: 5000,
    maxRooms: 1000,
    reactionBucket: [10, 3],
    chatBucket: [5, 1],
    queueBucket: [10, 0.5],
    playheadBucket: [5, 4],
    pingBucket: [20, 10],
    frameBucket: [60, 30],
    createRoomBucket: [5, 1 / 60],
    restBucket: [30, 5],
    validateOutgoing: false,
    serverVersion: '0.1.0',
  };
}

function int(name: string, fallback: number, min: number, max: number): number {
  const raw = process.env[name];
  if (raw === undefined || raw === '') return fallback;
  const n = Number(raw);
  if (!Number.isSafeInteger(n) || n < min || n > max) throw new Error(`${name} must be an integer in [${min}, ${max}]`);
  return n;
}

/** Reads JAM_* environment variables over the defaults. Unknown values fail startup. */
export function configFromEnv(): JamConfig {
  const c = defaultConfig();
  c.host = process.env['JAM_HOST'] || c.host;
  c.port = int('JAM_PORT', c.port, 0, 65535);
  const origins = process.env['JAM_ALLOWED_ORIGINS'];
  if (origins) {
    c.allowedOrigins = origins.split(',').map((o) => o.trim()).filter(Boolean);
    for (const o of c.allowedOrigins) {
      const u = new URL(o);
      if (u.origin !== o || u.protocol !== 'https:') throw new Error(`JAM_ALLOWED_ORIGINS: ${o} is not an https origin`);
    }
  }
  c.trustProxy = process.env['JAM_TRUST_PROXY'] === '1';
  c.failoverGraceMs = int('JAM_FAILOVER_GRACE_MS', c.failoverGraceMs, 0, 600000);
  c.idleTtlMs = int('JAM_IDLE_TTL_MS', c.idleTtlMs, 1000, 7 * 24 * 3600 * 1000);
  c.sweepIntervalMs = int('JAM_SWEEP_INTERVAL_MS', c.sweepIntervalMs, 100, 3600 * 1000);
  c.transitionLeadMs = int('JAM_TRANSITION_LEAD_MS', c.transitionLeadMs, 500, 10000);
  return c;
}
