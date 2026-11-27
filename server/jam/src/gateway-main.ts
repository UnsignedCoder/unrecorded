/**
 * Entry point of the `jam-gateway` deployable (11.1): `node src/gateway-main.ts`.
 * Needs JAM_REDIS_* (JAM_OPERATIONS.md). On SIGTERM it drains (11.5): /healthz turns 503 so the
 * load balancer stops sending new sockets, then open sockets close with 1001 over
 * JAM_DRAIN_WINDOW_MS (20 s by default) and clients reconnect to the remaining gateways.
 */
import './env.ts';
import { configFromEnv } from './config.ts';
import { redisOptionsFromEnv } from './redis/RedisClient.ts';
import { startGatewayRole } from './roles.ts';
import { log } from './util/log.ts';

const config = configFromEnv();
const role = await startGatewayRole(config, await redisOptionsFromEnv('gateway'));

let bStopping = false;
const shutdown = (signal: string): void => {
  if (bStopping) return;
  bStopping = true;
  log('info', 'server.shutdown', { signal, role: 'gateway', drain_ms: config.drainWindowMs });
  void role.close(signal === 'SIGTERM').then(() => process.exit(0));
  setTimeout(() => process.exit(1), config.drainWindowMs + 10000).unref();
};
process.on('SIGTERM', () => shutdown('SIGTERM'));
process.on('SIGINT', () => shutdown('SIGINT'));
