/**
 * The split deployables (11.1): `jam-orchestrator` (stateless: REST, rules, timers; state in
 * Redis) and `jam-gateway` (sockets and fan-out). Both run the same image with a different
 * entry point (orchestrator-main.ts, gateway-main.ts); the single process (server.ts, main.ts)
 * stays the Phase 10 deployment and the test default.
 */
import { randomBytes } from 'node:crypto';
import type { JamConfig } from './config.ts';
import { Protocol } from './protocol/Protocol.ts';
import { Orchestrator } from './orchestrator/Orchestrator.ts';
import { Gateway } from './gateway/Gateway.ts';
import { RedisBus } from './bus/RedisBus.ts';
import { RedisStateStore } from './store/RedisStateStore.ts';
import { RedisConnection, type RedisOptions } from './redis/RedisClient.ts';
import { Heartbeat, LiveMembers, MEMBER_KEYS } from './cluster/Membership.ts';
import { RedisFlagSource, RedisRoomLock, RedisSummarySink, RedisTimers, Reaper } from './cluster/Coordination.ts';
import { JamMetrics } from './metrics/Metrics.ts';
import { Flags } from './flags/Flags.ts';
import { startEdge, startMetricsServer, type Edge } from './http/Edge.ts';
import { log } from './util/log.ts';

/** A running role. */
export interface RoleHandle {
  instanceId: string;
  port: number;
  metricsPort: number;
  metrics: JamMetrics;
  /** Graceful stop: a gateway drains its sockets over drainWindowMs first. */
  close(bDrain?: boolean): Promise<void>;
}

/** A gateway role, with the pieces tests poke at. */
export interface GatewayRole extends RoleHandle {
  gateway: Gateway;
  bus: RedisBus;
  /** Dies without a word: no disconnects, no goodbye from the member set (reaper tests). */
  Crash(): Promise<void>;
}

/** An orchestrator role. */
export interface OrchestratorRole extends RoleHandle {
  orchestrator: Orchestrator;
  store: RedisStateStore;
  bus: RedisBus;
  flags: Flags;
}

/**
 * Readiness for /healthz: unhealthy only after Redis has been gone for 10 s. A shorter blip must not
 * flip health checks (HAProxy would pull every gateway at once: seen in the load test), and the
 * write-ahead buffers cover it anyway.
 */
function readiness(...conns: RedisConnection[]): () => boolean {
  let downSince = 0;
  return () => {
    if (conns.every((c) => c.Ready)) {
      downSince = 0;
      return true;
    }
    if (downSince === 0) downSince = performance.now();
    return performance.now() - downSince < 10000;
  };
}

function instanceId(prefix: string): string {
  return `${prefix}-${randomBytes(4).toString('hex')}`;
}

async function openPair(redis: RedisOptions, id: string, metrics: JamMetrics): Promise<{ pub: RedisConnection; sub: RedisConnection }> {
  const pub = new RedisConnection({ ...redis, name: `${id}-cmd` });
  const sub = new RedisConnection({ ...redis, name: `${id}-sub`, commandTimeoutMs: 2000 });
  for (const [c, name] of [[pub, 'cmd'], [sub, 'sub']] as const) {
    c.on('ready', () => metrics.RedisUp.set({ conn: name }, 1));
    c.on('down', () => metrics.RedisUp.set({ conn: name }, 0));
  }
  await Promise.all([pub.Open(), sub.Open()]);
  metrics.RedisUp.set({ conn: 'cmd' }, 1);
  metrics.RedisUp.set({ conn: 'sub' }, 1);
  return { pub, sub };
}

/** Starts a stateless orchestrator: REST edge, rules, shared timers, reaper. */
export async function startOrchestratorRole(config: JamConfig, redis: RedisOptions, id = instanceId('orch')): Promise<OrchestratorRole> {
  const metrics = new JamMetrics('orchestrator', config.bDefaultMetrics);
  const { pub, sub } = await openPair(redis, id, metrics);
  const store = new RedisStateStore(pub, { ttlMs: config.idleTtlMs + 3600 * 1000 }, metrics);
  const bus = new RedisBus(pub, sub, id, null, metrics);
  const flags = new Flags(config.region, { jamEnabled: config.jamEnabled, regionEnabled: config.jamRegionEnabled }, new RedisFlagSource(pub));
  const orchestrator = new Orchestrator(config, bus, store, {
    lock: new RedisRoomLock(pub, metrics),
    timers: new RedisTimers(pub),
    summaries: new RedisSummarySink(pub, metrics),
    metrics,
    flags,
    instanceId: id,
  });
  orchestrator.Start();
  const heartbeat = new Heartbeat(pub, MEMBER_KEYS.orchestrators, id);
  await heartbeat.Start();
  const reaper = new Reaper(pub, (sessionId, gw) => orchestrator.ReapGateway(sessionId, gw), metrics);
  reaper.Start();
  const protocol = new Protocol();
  const edge: Edge = await startEdge({ config, protocol, orchestrator, gateway: null, metrics, bReady: readiness(pub) });
  const metricsServer = config.metricsPort >= 0 ? await startMetricsServer(metrics, config.metricsHost, config.metricsPort) : null;
  log('info', 'role.started', { role: 'orchestrator', id });
  return {
    instanceId: id,
    port: edge.port,
    metricsPort: metricsServer?.port ?? 0,
    metrics,
    orchestrator,
    store,
    bus,
    flags,
    close: async () => {
      reaper.Stop();
      await heartbeat.Stop();
      orchestrator.Stop();
      await edge.close();
      await metricsServer?.close();
      pub.Close();
      sub.Close();
    },
  };
}

/** Starts a gateway: sockets, handshake, fan-out. */
export async function startGatewayRole(config: JamConfig, redis: RedisOptions, id = instanceId('gw')): Promise<GatewayRole> {
  const metrics = new JamMetrics('gateway', config.bDefaultMetrics);
  const { pub, sub } = await openPair(redis, id, metrics);
  const orchestrators = new LiveMembers(pub, MEMBER_KEYS.orchestrators);
  await orchestrators.Start();
  const bus = new RedisBus(pub, sub, id, orchestrators, metrics);
  const flags = new Flags(config.region, { jamEnabled: config.jamEnabled, regionEnabled: config.jamRegionEnabled }, new RedisFlagSource(pub));
  const protocol = new Protocol();
  const gateway = new Gateway(config, bus, protocol, { instanceId: id, metrics, flags });
  gateway.Start();
  const heartbeat = new Heartbeat(pub, MEMBER_KEYS.gateways, id);
  await heartbeat.Start();
  const edge = await startEdge({ config, protocol, orchestrator: null, gateway, metrics, bReady: readiness(pub, sub) });
  const metricsServer = config.metricsPort >= 0 ? await startMetricsServer(metrics, config.metricsHost, config.metricsPort) : null;
  log('info', 'role.started', { role: 'gateway', id });
  let bDead = false;
  return {
    instanceId: id,
    port: edge.port,
    metricsPort: metricsServer?.port ?? 0,
    metrics,
    gateway,
    bus,
    Crash: async () => {
      bDead = true;
      heartbeat.Halt();
      pub.Close();
      sub.Close();
      gateway.Stop();
      orchestrators.Stop();
      await edge.close();
      await metricsServer?.close();
    },
    close: async (bDrain = false) => {
      if (bDead) return;
      if (bDrain) await gateway.Drain(config.drainWindowMs);
      // A clean stop says goodbye for each socket (disconnect messages) before leaving the set.
      gateway.Stop();
      await bus.Drain();
      await heartbeat.Stop();
      orchestrators.Stop();
      await edge.close();
      await metricsServer?.close();
      pub.Close();
      sub.Close();
    },
  };
}
