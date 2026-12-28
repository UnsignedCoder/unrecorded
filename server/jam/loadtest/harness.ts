/**
 * The Jam load test (11.8): `node loadtest/harness.ts` (see TESTING.md for the container command).
 *
 * Creates ROOMS rooms over REST, then runs CLIENTS participants (CLIENTS / ROOMS per room, the
 * first being the host) across worker threads, joining in a staggered ramp, behaving at realistic
 * rates for STEADY seconds, and asserts the SLO table (slo.ts). Prints a report and writes JSON.
 *
 * Environment: JAM_LT_URL (http://haproxy:8080), JAM_LT_ROOMS (200), JAM_LT_CLIENTS (10000),
 * JAM_LT_RAMP_S (120), JAM_LT_STEADY_S (300), JAM_LT_WORKERS (cores, at most 8), JAM_LT_OUT.
 * The server must be started with the load-test limits (TESTING.md): one harness address opens
 * thousands of sockets and creates hundreds of rooms.
 */
import { Worker } from 'node:worker_threads';
import { availableParallelism } from 'node:os';
import { request } from 'node:http';
import { writeFileSync } from 'node:fs';
import { SLOS } from './slo.ts';
import type { WorkerInput, WorkerStats } from './worker.ts';

const env = (k: string, d: string): string => process.env[k] || d;
const url = env('JAM_LT_URL', 'http://127.0.0.1:8788');
const roomsN = Number(env('JAM_LT_ROOMS', '200'));
const clientsN = Number(env('JAM_LT_CLIENTS', '10000'));
const rampMs = Number(env('JAM_LT_RAMP_S', '120')) * 1000;
const steadyMs = Number(env('JAM_LT_STEADY_S', '300')) * 1000;
const workersN = Math.max(1, Math.min(roomsN, Number(env('JAM_LT_WORKERS', String(Math.min(8, availableParallelism()))))));
const perRoom = Math.floor(clientsN / roomsN);
if (perRoom < 2 || perRoom > 50) throw new Error(`clients per room must be 2..50 (got ${perRoom})`);

function post(path: string, body: unknown): Promise<{ status: number; json: any }> {
  const u = new URL(path, url);
  const data = JSON.stringify(body);
  return new Promise((resolve, reject) => {
    const req = request({ host: u.hostname, port: u.port, path: u.pathname, method: 'POST', agent: false, headers: { 'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(data) } }, (res) => {
      const chunks: Buffer[] = [];
      res.on('data', (c: Buffer) => chunks.push(c));
      res.on('end', () => resolve({ status: res.statusCode ?? 0, json: JSON.parse(Buffer.concat(chunks).toString('utf8') || '{}') }));
    });
    req.on('error', reject);
    req.end(data);
  });
}

console.log(`load test: ${roomsN} rooms x ${perRoom} clients = ${roomsN * perRoom} sockets, ramp ${rampMs / 1000} s, steady ${steadyMs / 1000} s, ${workersN} workers, ${url}`);
const rooms: WorkerInput['rooms'] = [];
for (let i = 0; i < roomsN; i++) {
  const r = await post('/v1/rooms', { room_name: `Load ${i}` });
  if (r.status !== 201) throw new Error(`CreateRoom ${i}: ${r.status} ${JSON.stringify(r.json)}`);
  rooms.push({ session_id: r.json.session_id, join_token: r.json.join_token, host_token: r.json.host_token });
}
console.log(`created ${rooms.length} rooms`);

const rates = { reactionEveryMs: 20000, chatEveryMs: 120000, queueAddEveryMs: 600000, skipEveryMs: 90000, driftReportEveryMs: 30000, driftReporterShare: 0.1 };
const startAt = Date.now() + 2000;
const per = Math.ceil(roomsN / workersN);
// Only as many workers as there are non-empty slices (9 rooms over 6 workers is 2, 2, 2, 2, 1 and
// an empty sixth): the filter used to run after the map, so a worker was still started for an
// empty slice and its result and errors were never awaited.
const usedWorkers = Math.ceil(roomsN / per);
const results: WorkerStats[] = await Promise.all(
  Array.from({ length: usedWorkers }, (_, w) => {
    const slice = rooms.slice(w * per, (w + 1) * per);
    const data: WorkerInput = { url, rooms: slice, clientsPerRoom: perRoom, roomOffset: w * per, roomsTotal: roomsN, rampMs, steadyMs, startAt, rates };
    return new Promise<WorkerStats>((resolve, reject) => {
      const worker = new Worker(new URL('./worker.ts', import.meta.url), { workerData: data, resourceLimits: { maxOldGenerationSizeMb: 2048 } });
      let bAnswered = false;
      worker.once('message', (m: WorkerStats) => {
        bAnswered = true;
        resolve(m);
        void worker.terminate();
      });
      worker.once('error', reject);
      // A worker that exits without reporting (crash, out of memory) would leave the run hanging.
      worker.once('exit', (code) => {
        if (!bAnswered) reject(new Error(`load-test worker ${w} exited with code ${code} before reporting`));
      });
    });
  }),
);

// Merge.
const sum = (k: keyof WorkerStats): number => results.reduce((n, r) => n + (r[k] as number), 0);
const hist: Record<string, number[]> = {};
for (const r of results) for (const [k, h] of Object.entries(r.hist)) hist[k] = hist[k] ? hist[k]!.map((v, i) => v + h[i]!) : [...h];
const pct = (k: string, q: number): number => {
  const h = hist[k];
  if (!h) return NaN;
  const n = h.reduce((a, b) => a + b, 0);
  if (n === 0) return NaN;
  let acc = 0;
  for (let i = 0; i < h.length; i++) {
    acc += h[i]!;
    if (acc >= q * n) return i;
  }
  return h.length - 1;
};
const count = (k: string): number => (hist[k] ?? []).reduce((a, b) => a + b, 0);
const errors: Record<string, number> = {};
for (const r of results) for (const [k, v] of Object.entries(r.errors)) errors[k] = (errors[k] ?? 0) + v;

const clients = sum('clients');
const stat: Record<string, number> = {};
for (const k of Object.keys(hist)) for (const [q, name] of [[0.5, 'p50'], [0.95, 'p95'], [0.99, 'p99'], [0.999, 'p999']] as const) stat[`${k}.${name}`] = pct(k, q);
stat['join_success_ratio'] = sum('joined') / clients;
stat['unexpected_close_ratio'] = sum('unexpectedCloses') / clients;
stat['seq_gap_ratio'] = sum('clientsWithGap') / clients;
stat['transition_on_time_ratio'] = sum('transitions') > 0 ? sum('transitionsOnTime') / sum('transitions') : NaN;
stat['internal_error_ratio'] = sum('internalErrors') / Math.max(1, sum('commandsSent'));

const durationS = (rampMs + steadyMs) / 1000;
const report = {
  at: new Date().toISOString(),
  config: { url, rooms: roomsN, clients_per_room: perRoom, sockets: clients, ramp_s: rampMs / 1000, steady_s: steadyMs / 1000, workers: usedWorkers, rates },
  totals: {
    joined: sum('joined'), join_failures: sum('joinFailures'), unexpected_closes: sum('unexpectedCloses'), dropped_clients: sum('droppedClients'), recovered_clients: sum('recoveredClients'), connected_at_end: sum('connectedAtEnd'), reconnects: sum('reconnects'),
    clients_with_gap: sum('clientsWithGap'), gaps: sum('gaps'), transitions: sum('transitions'), transitions_on_time: sum('transitionsOnTime'),
    commands_sent: sum('commandsSent'), acks: sum('acks'), errors, frames_in: sum('framesIn'), frames_in_per_s: Math.round(sum('framesIn') / durationS),
    commands_per_s: Math.round(sum('commandsSent') / durationS), samples: Object.fromEntries(Object.keys(hist).map((k) => [k, count(k)])),
    drift_reports: sum('driftReports'), drift_report_failures: sum('driftReportFailures'),
  },
  stats: stat,
  slos: SLOS.map((s) => {
    const v = stat[s.stat] ?? NaN;
    const bPass = Number.isFinite(v) && (s.op === '<' ? v < s.limit : v >= s.limit);
    return { ...s, value: v, pass: bPass };
  }),
};

console.log(JSON.stringify(report.totals, null, 1));
console.log('\nSLO                                                        target        measured   result');
for (const s of report.slos) {
  const fmt = (x: number): string => (s.unit === 'ratio' ? x.toFixed(5) : `${x} ms`);
  console.log(`${s.id.padEnd(4)} ${s.what.padEnd(55)} ${(s.op + ' ' + fmt(s.limit)).padEnd(13)} ${fmt(s.value).padEnd(10)} ${s.pass ? 'PASS' : 'FAIL'}`);
}
const out = process.env['JAM_LT_OUT'];
if (out) writeFileSync(out, JSON.stringify(report, null, 2));
process.exit(report.slos.every((s) => s.pass) ? 0 : 1);
