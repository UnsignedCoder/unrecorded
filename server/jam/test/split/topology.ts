/**
 * The split deployment inside one test process (11.1): two orchestrators and two gateways on a
 * real Redis, behind a tiny proxy that plays the load balancer. REST goes to the first
 * orchestrator; WebSocket upgrades alternate between the gateways, so every room spans both
 * gateways and commands reach an orchestrator that usually isn't the REST one. This is the
 * hardest routing case: the FR suite passing here shows seq ownership, room channels, the room
 * lease and write-then-broadcast hold across processes.
 *
 * Needs JAM_TEST_REDIS (host:port) and JAM_TEST_REDIS_PASSWORD; `npm run test:split` sets both
 * for the container that tools/redis-test.ps1 starts (TESTING.md).
 */
import { createServer, request as httpRequest, type IncomingMessage } from 'node:http';
import { connect } from 'node:net';
import type { AddressInfo } from 'node:net';
import type { Duplex } from 'node:stream';
import { defaultConfig, type JamConfig } from '../../src/config.ts';
import { startGatewayRole, startOrchestratorRole, type GatewayRole, type OrchestratorRole } from '../../src/roles.ts';
import { RedisConnection, type RedisOptions } from '../../src/redis/RedisClient.ts';
import type { JamServer } from '../../src/server.ts';
import { MemorySummarySink } from '../../src/persist/Summary.ts';

/** Redis options for tests, or null when no test Redis is configured. */
export function testRedis(): RedisOptions | null {
  const hp = process.env['JAM_TEST_REDIS'];
  if (!hp) return null;
  const i = hp.lastIndexOf(':');
  const o: RedisOptions = { host: hp.slice(0, i), port: Number(hp.slice(i + 1)), name: 'test', commandTimeoutMs: 1000 };
  const pw = process.env['JAM_TEST_REDIS_PASSWORD'];
  if (pw) o.password = pw;
  return o;
}

let bFlushed = false;

/** Empties the test database once per test process. */
export async function flushOnce(redis: RedisOptions): Promise<void> {
  if (bFlushed) return;
  bFlushed = true;
  const c = new RedisConnection({ ...redis, name: 'test-flush' });
  await c.Open();
  await c.Command(['FLUSHDB']);
  c.Close();
}

/** The split topology, shaped like a JamServer so the FR tests run unchanged. */
export interface SplitServer extends JamServer {
  orchestrators: OrchestratorRole[];
  gateways: GatewayRole[];
}

/** Starts 2 orchestrators, 2 gateways and the proxy. */
export async function startSplit(overrides: Partial<JamConfig>, redis: RedisOptions, counts = { orchestrators: 2, gateways: 2 }): Promise<SplitServer> {
  await flushOnce(redis);
  const config: JamConfig = { ...defaultConfig(), ...overrides, port: 0, host: '127.0.0.1' };
  const orchestrators: OrchestratorRole[] = [];
  for (let i = 0; i < counts.orchestrators; i++) orchestrators.push(await startOrchestratorRole(config, redis));
  const gateways: GatewayRole[] = [];
  for (let i = 0; i < counts.gateways; i++) gateways.push(await startGatewayRole(config, redis));

  let next = 0;
  const sockets = new Set<Duplex>();
  const proxy = createServer((req, res) => {
    const up = httpRequest({ host: '127.0.0.1', port: orchestrators[0]!.port, method: req.method, path: req.url, headers: req.headers, agent: false }, (r) => {
      res.writeHead(r.statusCode ?? 502, r.headers);
      r.pipe(res);
    });
    up.on('error', () => res.destroy());
    req.pipe(up);
  });
  proxy.on('connection', (s) => {
    sockets.add(s);
    s.on('close', () => sockets.delete(s));
  });
  proxy.on('upgrade', (req: IncomingMessage, socket: Duplex, head: Buffer) => {
    // Like a load balancer with health checks: skip draining gateways, and try the next one when
    // a gateway is gone (connection refused).
    const live = gateways.filter((g) => !g.gateway.IsDraining());
    const start = next++;
    const attempt = (n: number): void => {
      const gw = live[(start + n) % Math.max(1, live.length)];
      if (!gw || n >= live.length) {
        socket.destroy();
        return;
      }
      let bConnected = false;
      const up = connect({ host: '127.0.0.1', port: gw.port }, () => {
        bConnected = true;
        const lines = [`${req.method} ${req.url} HTTP/1.1`];
        for (let i = 0; i + 1 < req.rawHeaders.length; i += 2) lines.push(`${req.rawHeaders[i]}: ${req.rawHeaders[i + 1]}`);
        up.write(`${lines.join('\r\n')}\r\n\r\n`);
        if (head.length) up.write(head);
        socket.pipe(up).pipe(socket);
      });
      sockets.add(up);
      up.on('close', () => {
        sockets.delete(up);
        if (bConnected) socket.destroy();
      });
      up.on('error', () => {
        if (!bConnected) attempt(n + 1);
        else socket.destroy();
      });
      socket.on('close', () => up.destroy());
    };
    socket.on('error', () => socket.destroy());
    attempt(0);
  });
  await new Promise<void>((r) => proxy.listen(0, '127.0.0.1', () => r()));
  const port = (proxy.address() as AddressInfo).port;

  const gatewayFacade = {
    get OutgoingViolations(): number {
      return gateways.reduce((n, g) => n + g.gateway.OutgoingViolations, 0);
    },
    ConnectionCount: (): number => gateways.reduce((n, g) => n + g.gateway.ConnectionCount(), 0),
  };
  const o0 = orchestrators[0]!;
  return {
    port,
    url: `http://127.0.0.1:${port}`,
    config,
    orchestrator: o0.orchestrator,
    gateway: gatewayFacade as unknown as JamServer['gateway'],
    // Connect is single-process only (ADR-0200): the split roles don't serve it.
    connect: null,
    bus: o0.bus,
    store: o0.store,
    metrics: o0.metrics,
    flags: o0.flags,
    summaries: new MemorySummarySink(),
    metricsPort: 0,
    orchestrators,
    gateways,
    close: async () => {
      for (const s of sockets) s.destroy();
      await new Promise<void>((r) => proxy.close(() => r()));
      for (const g of gateways) await g.close();
      for (const o of orchestrators) await o.close();
    },
  };
}
