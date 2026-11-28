/**
 * One process, both halves (10.2.3, and the "single" mode of Phase 11): the HTTP edge routes REST
 * to the orchestrator and WebSocket upgrades to the gateway, with the in-process Bus and the
 * in-memory StateStore between. The split deployables are in roles.ts.
 */
import { defaultConfig, type JamConfig } from './config.ts';
import { InProcessBus } from './bus/InProcessBus.ts';
import { InMemoryStateStore } from './store/InMemoryStateStore.ts';
import { Orchestrator } from './orchestrator/Orchestrator.ts';
import { Gateway } from './gateway/Gateway.ts';
import { Protocol } from './protocol/Protocol.ts';
import { JamMetrics } from './metrics/Metrics.ts';
import { Flags } from './flags/Flags.ts';
import { MemorySummarySink } from './persist/Summary.ts';
import { startEdge, startMetricsServer } from './http/Edge.ts';
import { ConnectGateway } from './connect/ConnectGateway.ts';
import { ConnectWeb } from './connect/ConnectWeb.ts';
import type { StateStore } from './store/StateStore.ts';
import type { Bus } from './bus/Bus.ts';

/** A running server. */
export interface JamServer {
  port: number;
  /** http://host:port */
  url: string;
  config: JamConfig;
  orchestrator: Orchestrator;
  gateway: Gateway;
  /** Unrecorded Connect (ADR-0200), null when JAM_CONNECT_ENABLED=0. */
  connect: ConnectGateway | null;
  bus: Bus;
  store: StateStore;
  metrics: JamMetrics;
  flags: Flags;
  summaries: MemorySummarySink;
  /** Port of the internal /metrics listener, or 0 when it is off. */
  metricsPort: number;
  close(): Promise<void>;
}

/** Starts a server. Pass overrides to shrink timers in tests; port 0 picks a free port. */
export async function startJamServer(overrides: Partial<JamConfig> = {}): Promise<JamServer> {
  const config: JamConfig = { ...defaultConfig(), ...overrides };
  const protocol = new Protocol();
  const bus = new InProcessBus();
  const store = new InMemoryStateStore();
  const metrics = new JamMetrics('single', config.bDefaultMetrics);
  const flags = new Flags(config.region, { jamEnabled: config.jamEnabled, regionEnabled: config.jamRegionEnabled });
  const summaries = new MemorySummarySink();
  const orchestrator = new Orchestrator(config, bus, store, { metrics, flags, summaries });
  const gateway = new Gateway(config, bus, protocol, { metrics, flags, instanceId: 'gw0' });
  orchestrator.Start();
  gateway.Start();
  const connect = config.connectEnabled ? new ConnectGateway(config, protocol) : null;
  connect?.Start();
  const connectWeb = config.connectEnabled ? new ConnectWeb() : null;
  const edge = await startEdge({ config, protocol, orchestrator, gateway, metrics, connect, connectWeb });
  const metricsServer = config.metricsPort >= 0 ? await startMetricsServer(metrics, config.metricsHost, config.metricsPort) : null;

  return {
    port: edge.port,
    url: `http://${config.host.includes(':') ? `[${config.host}]` : config.host}:${edge.port}`,
    config,
    orchestrator,
    gateway,
    connect,
    bus,
    store,
    metrics,
    flags,
    summaries,
    metricsPort: metricsServer?.port ?? 0,
    close: async () => {
      orchestrator.Stop();
      gateway.Stop();
      connect?.Stop();
      await metricsServer?.close();
      await edge.close();
    },
  };
}
