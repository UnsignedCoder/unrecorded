/**
 * Entry point of the `jam-orchestrator` deployable (11.1): `node src/orchestrator-main.ts`.
 * Needs JAM_REDIS_* (JAM_OPERATIONS.md). Stateless: any number can run; SIGTERM stops cleanly.
 */
import './env.ts';
import { configFromEnv } from './config.ts';
import { redisOptionsFromEnv } from './redis/RedisClient.ts';
import { startOrchestratorRole } from './roles.ts';
import { log } from './util/log.ts';

const role = await startOrchestratorRole(configFromEnv(), await redisOptionsFromEnv('orchestrator'));

let bStopping = false;
const shutdown = (signal: string): void => {
  if (bStopping) return; // a second signal must not run the shutdown twice (as gateway-main.ts)
  bStopping = true;
  log('info', 'server.shutdown', { signal, role: 'orchestrator' });
  void role.close().then(() => process.exit(0));
  setTimeout(() => process.exit(1), 10000).unref();
};
process.on('SIGTERM', () => shutdown('SIGTERM'));
process.on('SIGINT', () => shutdown('SIGINT'));
