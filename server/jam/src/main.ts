/**
 * Entry point: `node src/main.ts` (Node 25 strips the types; there is no build step).
 * env.ts is imported first so its settings exist before ws is evaluated.
 */
import './env.ts';
import { configFromEnv } from './config.ts';
import { startJamServer } from './server.ts';
import { log } from './util/log.ts';

const server = await startJamServer(configFromEnv());

const shutdown = (signal: string): void => {
  log('info', 'server.shutdown', { signal });
  void server.close().then(() => process.exit(0));
  setTimeout(() => process.exit(1), 5000).unref();
};
process.on('SIGTERM', () => shutdown('SIGTERM'));
process.on('SIGINT', () => shutdown('SIGINT'));
