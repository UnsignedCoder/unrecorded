/**
 * Entry point of the `jam-persist` deployable (11.3): `node src/persist-main.ts`. Reads the
 * summary stream from Redis (JAM_REDIS_*) and writes Postgres as jam_writer (JAM_PG_*).
 */
import './env.ts';
import { hostname } from 'node:os';
import { configFromEnv } from './config.ts';
import { RedisConnection, redisOptionsFromEnv } from './redis/RedisClient.ts';
import { connectPg, pgOptionsFromEnv, PgSummaryWriter } from './persist/Postgres.ts';
import { PersistWorker } from './persist/Worker.ts';
import { JamMetrics } from './metrics/Metrics.ts';
import { startMetricsServer } from './http/Edge.ts';
import { log } from './util/log.ts';

const config = configFromEnv();
const metrics = new JamMetrics('persist', true);
const redis = new RedisConnection({ ...(await redisOptionsFromEnv('persist')), commandTimeoutMs: 5000 });
await redis.Open();
const sql = connectPg(await pgOptionsFromEnv('writer'));
const worker = new PersistWorker(redis, new PgSummaryWriter(sql), `persist-${hostname().slice(0, 40)}`, metrics);
await worker.Start();
const metricsServer = config.metricsPort >= 0 ? await startMetricsServer(metrics, config.metricsHost, config.metricsPort) : null;
log('info', 'role.started', { role: 'persist' });

let bStopping = false;
const shutdown = (signal: string): void => {
  if (bStopping) return; // a second signal must not run the shutdown twice (as gateway-main.ts)
  bStopping = true;
  log('info', 'server.shutdown', { signal, role: 'persist' });
  void (async () => {
    await worker.Stop();
    await sql.end({ timeout: 5 });
    redis.Close();
    await metricsServer?.close();
    process.exit(0);
  })();
  setTimeout(() => process.exit(1), 10000).unref();
};
process.on('SIGTERM', () => shutdown('SIGTERM'));
process.on('SIGINT', () => shutdown('SIGINT'));
