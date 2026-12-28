import { ServerIdentity } from './identity/ServerIdentity.ts';
import { parseFlag } from './flags/Flags.ts';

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
  /** Deployment region name for jam_region_enabled (11.7.1). */
  region: string;
  /** Defaults of the two kill switches; the jam:flags Redis hash overrides them at runtime. */
  jamEnabled: boolean;
  jamRegionEnabled: boolean;
  /** Internal /metrics listener; port -1 turns it off (the default in tests). */
  metricsHost: string;
  metricsPort: number;
  /** Also export Node process metrics (event loop lag, heap, GC). */
  bDefaultMetrics: boolean;
  /** Connection draining on SIGTERM: sockets are closed over this window (11.5). */
  drainWindowMs: number;
  /**
   * The server's signing identity (ADR-0190): answers POST /v1/server-auth and server_auth on the
   * socket. Null: no identity key, so clients that pinned one refuse this server (custom servers
   * without a key, tests).
   */
  serverIdentity: ServerIdentity | null;
  // --- Unrecorded Connect (plan 10.10, ADR-0200) ---
  /** Serve /v1/connect/ws and the phone remote at /connect/ (single process only). */
  connectEnabled: boolean;
  /** Largest frame on a Connect socket (a transfer carries up to 100 tracks, sealed). */
  connectMaxMessageBytes: number;
  /** Devices online in one group at once. */
  connectMaxDevices: number;
  /** Groups with someone online, plus remembered empty ones (denylists). */
  connectMaxGroups: number;
  /** Sealed boxes per socket: [burst, per second]. */
  connectRelayBucket: [number, number];
  /**
   * Bytes a socket may have relayed, counted once per recipient (a broadcast to 9 devices costs 9
   * times its size): [burst, per second]. Caps the fan-out amplification of broadcasts (own-code
   * exploit review 2026-11-28, ADR-0230).
   */
  connectRelayBytesBucket: [number, number];
  /** Device ids remembered as removed per group (remove_device); past this the oldest go first (ADR-0230). */
  connectMaxDeniedPerGroup: number;
  /** pair_start per socket. */
  connectPairStartBucket: [number, number];
  /** pair_hello (a code typed in) per IP: the brute-force limit. */
  connectPairHelloBucket: [number, number];
  /** pair_hello for the whole server, whoever sends it (distributed guessing). */
  connectPairGlobalBucket: [number, number];
  /** How long a shown code can be redeemed. */
  connectPairCodeTtlMs: number;
  /** How long a redeemed pairing may take until approved. */
  connectPairTtlMs: number;
  /** Concurrent pairings per group. */
  connectMaxPairingsPerGroup: number;
  /** How long a retired group id keeps refusing hellos. */
  connectRetireTtlMs: number;
  /**
   * The public https origin the phone remote is served from ("https://52.19.60.1"). Pages from
   * there may open Connect sockets. Unset: the request's own scheme and Host (local tests).
   */
  connectWebOrigin: string | null;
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
    serverVersion: '0.4.0',
    region: 'local',
    jamEnabled: true,
    jamRegionEnabled: true,
    metricsHost: '127.0.0.1',
    metricsPort: -1,
    bDefaultMetrics: false,
    drainWindowMs: 20000,
    serverIdentity: null,
    connectEnabled: true,
    connectMaxMessageBytes: 64 * 1024,
    connectMaxDevices: 10,
    connectMaxGroups: 10000,
    connectRelayBucket: [60, 20],
    connectRelayBytesBucket: [1024 * 1024, 256 * 1024],
    connectMaxDeniedPerGroup: 32,
    connectPairStartBucket: [3, 0.1],
    connectPairHelloBucket: [5, 0.1],
    connectPairGlobalBucket: [60, 2],
    connectPairCodeTtlMs: 120000,
    connectPairTtlMs: 180000,
    connectMaxPairingsPerGroup: 3,
    connectRetireTtlMs: 30 * 24 * 3600 * 1000,
    connectWebOrigin: null,
  };
}

/** A 0/1 switch from the environment: unset or empty is the default, anything but 0 or 1 fails. */
function flag(name: string, fallback: boolean): boolean {
  const v = parseFlag(process.env[name]);
  if (v === 'invalid') throw new Error(`${name} must be 0 or 1`);
  return v === 'unset' ? fallback : v === 'on';
}

function int(name: string, fallback: number, min: number, max: number): number {
  const raw = process.env[name];
  if (raw === undefined || raw === '') return fallback;
  const n = Number(raw);
  if (!Number.isSafeInteger(n) || n < min || n > max) throw new Error(`${name} must be an integer in [${min}, ${max}]`);
  return n;
}

/** A token bucket "burst,perSecond" from the environment. */
function pair(name: string, fallback: [number, number]): [number, number] {
  const raw = process.env[name];
  if (raw === undefined || raw === '') return fallback;
  const m = /^(\d{1,6}),(\d{1,6}(?:\.\d{1,6})?)$/.exec(raw);
  if (!m) throw new Error(`${name} must be "burst,perSecond"`);
  return [Number(m[1]), Number(m[2])];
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
  c.trustProxy = flag('JAM_TRUST_PROXY', c.trustProxy);
  c.failoverGraceMs = int('JAM_FAILOVER_GRACE_MS', c.failoverGraceMs, 0, 600000);
  c.idleTtlMs = int('JAM_IDLE_TTL_MS', c.idleTtlMs, 1000, 7 * 24 * 3600 * 1000);
  c.sweepIntervalMs = int('JAM_SWEEP_INTERVAL_MS', c.sweepIntervalMs, 100, 3600 * 1000);
  c.transitionLeadMs = int('JAM_TRANSITION_LEAD_MS', c.transitionLeadMs, 500, 10000);
  const region = process.env['JAM_REGION'];
  if (region) {
    if (!/^[a-z0-9-]{1,32}$/.test(region)) throw new Error('JAM_REGION must be 1 to 32 of a-z, 0-9, -');
    c.region = region;
  }
  c.jamEnabled = flag('JAM_ENABLED', c.jamEnabled);
  c.jamRegionEnabled = flag('JAM_REGION_ENABLED', c.jamRegionEnabled);
  c.metricsHost = process.env['JAM_METRICS_HOST'] || c.metricsHost;
  c.metricsPort = int('JAM_METRICS_PORT', c.metricsPort, -1, 65535);
  c.bDefaultMetrics = c.metricsPort >= 0;
  c.drainWindowMs = int('JAM_DRAIN_WINDOW_MS', c.drainWindowMs, 0, 600000);
  // Capacity knobs, raised for the load test (one harness IP opens thousands of sockets).
  c.maxConnectionsPerIp = int('JAM_MAX_CONNECTIONS_PER_IP', c.maxConnectionsPerIp, 1, 100000);
  c.maxConnectionsTotal = int('JAM_MAX_CONNECTIONS', c.maxConnectionsTotal, 1, 200000);
  c.maxRooms = int('JAM_MAX_ROOMS', c.maxRooms, 1, 1000000);
  c.restBucket = pair('JAM_REST_BUCKET', c.restBucket);
  c.createRoomBucket = pair('JAM_CREATE_ROOM_BUCKET', c.createRoomBucket);
  // Unrecorded Connect (ADR-0200).
  c.connectEnabled = flag('JAM_CONNECT_ENABLED', c.connectEnabled);
  c.connectMaxGroups = int('JAM_CONNECT_MAX_GROUPS', c.connectMaxGroups, 1, 1000000);
  c.connectPairHelloBucket = pair('JAM_CONNECT_PAIR_BUCKET', c.connectPairHelloBucket);
  const webOrigin = process.env['JAM_CONNECT_ORIGIN'];
  if (webOrigin) {
    const u = new URL(webOrigin);
    if (u.origin !== webOrigin || u.protocol !== 'https:') throw new Error('JAM_CONNECT_ORIGIN must be an https origin such as https://52.19.60.1');
    c.connectWebOrigin = webOrigin;
  }
  // ADR-0190: JAM_SERVER_KEY_FILE (PKCS#8 PEM, Ed25519, generated on the server), JAM_SERVER_ID
  // (defaults to JAM_REGION), JAM_TLS_CERT_DIR (the front end's certificate storage, read-only).
  const keyFile = process.env['JAM_SERVER_KEY_FILE'];
  if (keyFile) {
    const serverId = process.env['JAM_SERVER_ID'] || c.region;
    if (!/^[a-z0-9-]{1,32}$/.test(serverId)) throw new Error('JAM_SERVER_ID must be 1 to 32 of a-z, 0-9, -');
    c.serverIdentity = ServerIdentity.FromPemFile(keyFile, serverId, process.env['JAM_TLS_CERT_DIR'] || undefined);
  }
  return c;
}
