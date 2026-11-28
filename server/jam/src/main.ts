/**
 * Entry point: `node src/main.ts` (Node 25 strips the types; there is no build step).
 * env.ts is imported first so its settings exist before ws is evaluated.
 */
import './env.ts';
import { configFromEnv } from './config.ts';
import { startJamServer } from './server.ts';
import { log } from './util/log.ts';

const config = configFromEnv();
// ADR-0190: public facts only (id, fingerprint, how many certificates the proofs bind to).
if (config.serverIdentity) {
  log('info', 'server.identity', { server_id: config.serverIdentity.ServerId, key: config.serverIdentity.Fingerprint(), tls_certs: config.serverIdentity.CertHashes().length });
} else {
  log('warn', 'server.identity', { server_id: 'none', key: 'none: clients with a pinned key will refuse this server' });
}
const server = await startJamServer(config);

const shutdown = (signal: string): void => {
  log('info', 'server.shutdown', { signal });
  void server.close().then(() => process.exit(0));
  setTimeout(() => process.exit(1), 5000).unref();
};
process.on('SIGTERM', () => shutdown('SIGTERM'));
process.on('SIGINT', () => shutdown('SIGINT'));
