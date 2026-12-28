/**
 * Chaos scenarios (11.9) against the dev compose stack, run from the host:
 *
 *   docker compose -f deploy/compose.yaml --profile chaos up -d
 *   node chaos/run.ts [blackhole] [redis-kill] [host-quit] [gateway-kill]
 *
 * Each scenario prints its measurements and pass/fail criteria and writes chaos/results/<name>.json,
 * and puts the stack back however it ends (toxics removed, killed containers started, clients and
 * timers stopped), so a failed scenario doesn't break the next one.
 * Docker and Toxiproxy are driven by argument arrays, never through the host's shell; the one
 * `sh -c` runs inside the Sentinel container, to read its password file there. See TESTING.md, "Chaos".
 */
import { spawn, spawnSync } from 'node:child_process';
import { mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { ChaosClient, post, until } from './client.ts';
import { defaultConfig } from '../src/config.ts';

const here = dirname(fileURLToPath(import.meta.url));
const root = join(here, '..');
const EDGE = process.env['JAM_CHAOS_EDGE'] || 'http://127.0.0.1:8788';
const VIA_TOXI = 'http://127.0.0.1:18080';
const TOXI_API = 'http://127.0.0.1:8474';
const PROJECT = 'jam';
const NODE_IMAGE = 'node:26.13.1-alpine3.23@sha256:39d8c143e60e99ae98f014bebea1e72fc96d3c9bdf9504bc3a27af5c05bfa39f';
mkdirSync(join(here, 'results'), { recursive: true });

type Check = { what: string; pass: boolean; value: string };
const ws = (http: string): string => http.replace(/^http/, 'ws');
const sleep = (ms: number): Promise<void> => new Promise((r) => setTimeout(r, ms));
const track = (n: number): Record<string, unknown> => ({ video_id: `chaos${String(n).padStart(6, '0')}`, title: `Chaos ${n}`, artist: 'Chaos', duration_ms: 240000 });

function docker(...args: string[]): string {
  const r = spawnSync('docker', args, { encoding: 'utf8' });
  if (r.status !== 0) throw new Error(`docker ${args.join(' ')}: ${r.stderr.slice(0, 200)}`);
  return r.stdout.trim();
}

async function toxi(method: string, path: string, body?: unknown): Promise<unknown> {
  const r = await fetch(`${TOXI_API}${path}`, { method, headers: { 'Content-Type': 'application/json' }, ...(body ? { body: JSON.stringify(body) } : {}) });
  if (!r.ok && r.status !== 409 && r.status !== 404) throw new Error(`toxiproxy ${method} ${path}: ${r.status} ${await r.text()}`);
  return r.status === 204 ? null : r.json().catch(() => null);
}

async function room(base = EDGE): Promise<{ session_id: string; join_token: string; host_token: string }> {
  const r = await post(base, '/v1/rooms', { room_name: 'Chaos' });
  if (r.status !== 201) throw new Error(`CreateRoom ${r.status}`);
  return r.json;
}

function finish(name: string, data: Record<string, unknown>, checks: Check[]): boolean {
  const pass = checks.every((c) => c.pass);
  writeFileSync(join(here, 'results', `${name}.json`), JSON.stringify({ scenario: name, at: new Date().toISOString(), pass, checks, data }, null, 2));
  console.log(`\n== ${name}: ${pass ? 'PASS' : 'FAIL'}`);
  for (const c of checks) console.log(`   ${c.pass ? 'ok  ' : 'FAIL'} ${c.what}: ${c.value}`);
  return pass;
}

/** 11.9.1: the guest's network stalls for 2 s exactly while the host skips to the next track. */
async function blackhole(): Promise<boolean> {
  await toxi('POST', '/proxies', { name: 'edge', listen: '0.0.0.0:18080', upstream: 'haproxy:8080', enabled: true });
  const healToxics = async (): Promise<void> => {
    await toxi('DELETE', '/proxies/edge/toxics/stall_down');
    await toxi('DELETE', '/proxies/edge/toxics/stall_up');
  };
  await healToxics();
  const r = await room();
  const host = new ChaosClient(ws(EDGE), r, 'Host', r.host_token);
  const stalled = new ChaosClient(ws(VIA_TOXI), r, 'Stalled guest');
  const steady = new ChaosClient(ws(EDGE), r, 'Steady guest');
  let pulse: NodeJS.Timeout | undefined;
  try {
    await host.Join();
    await stalled.Join();
    await steady.Join();
    host.Send('queue_add', { track: track(1) });
    host.Send('queue_add', { track: track(2) });
    host.Send('playback', { action: 'play' });
    await until(() => steady.Seen.find((s) => s.type === 'state_delta' && s.payload.op === 'now_playing'), 5000, 'first track');
    pulse = setInterval(() => {
      const np = [...host.Seen].reverse().find((s) => s.type === 'state_delta' && s.payload.op === 'now_playing');
      if (np?.payload.now_playing) host.Send('playhead', { item_id: np.payload.now_playing.item_id, pos_ms: 1000, sampled_at_server_ms: Date.now(), playing: true });
    }, 1000);
    await sleep(1500);
    // Stall both directions for 2 s (a blackhole as TCP sees it: nothing arrives, then the
    // retransmitted bytes arrive together). Toxiproxy's latency toxic holds every chunk 2 s.
    await toxi('POST', '/proxies/edge/toxics', { name: 'stall_down', type: 'latency', stream: 'downstream', toxicity: 1, attributes: { latency: 2000, jitter: 0 } });
    await toxi('POST', '/proxies/edge/toxics', { name: 'stall_up', type: 'latency', stream: 'upstream', toxicity: 1, attributes: { latency: 2000, jitter: 0 } });
    const skipAt = Date.now();
    const cur = host.Seen.filter((s) => s.type === 'state_delta' && s.payload.op === 'now_playing').at(-1)!.payload.now_playing.item_id;
    host.Send('playback', { action: 'skip', from_item_id: cur });
    await sleep(2000);
    await healToxics();
    const healAt = Date.now();
    const isNext = (s: { type: string; payload: any; at: number }): boolean => s.type === 'state_delta' && s.payload.op === 'now_playing' && s.payload.now_playing?.item_id !== cur && s.at >= skipAt;
    const steadyGot = await until(() => steady.Seen.find((s) => isNext(s)), 5000, 'steady transition');
    const stalledGot = await until(() => stalled.Seen.find((s) => isNext(s) || (s.type === 'state_snapshot' && s.at >= skipAt && s.payload.room.now_playing?.item_id !== cur)), 10000, 'stalled transition');
    await sleep(1500);
    clearInterval(pulse);
    const startAt = steadyGot.payload.playback.at_server_ms;
    const finalStalled = stalled.LastSnapshot();
    stalled.Send('resync', {});
    await sleep(500);
    const afterResync = stalled.LastSnapshot();
    const data = {
      skip_to_start_lead_ms: startAt - skipAt,
      steady_margin_ms: startAt - steadyGot.at,
      stalled_late_by_ms: stalledGot.at - startAt,
      stalled_received_after_heal_ms: stalledGot.at - healAt,
      stalled_closes: stalled.Closes.length,
      stalled_gaps: stalled.Gaps,
      host_changes: steady.Seen.filter((s) => s.type === 'host_changed').length,
      stalled_got_delta: isNext(stalledGot),
    };
    return finish('blackhole', data, [
      { what: 'the unaffected guest got the transition before its scheduled start', pass: data.steady_margin_ms > 0, value: `${data.steady_margin_ms} ms early` },
      { what: 'the stall was real (the guest got it late)', pass: data.stalled_late_by_ms > 0, value: `${data.stalled_late_by_ms} ms after the scheduled start (the client hard-seeks)` },
      // A latency toxic releases what it held when it is removed, so the timing alone passes by
      // construction; what the server controls is that the delta itself arrives on the same socket
      // (not a snapshot after a resync or a reconnect).
      { what: 'the stalled guest got the transition itself within 2.5 s of the network coming back', pass: data.stalled_got_delta && data.stalled_received_after_heal_ms < 2500, value: `${data.stalled_got_delta ? 'delta' : 'snapshot'}, ${data.stalled_received_after_heal_ms} ms after heal` },
      { what: 'the stalled guest kept its socket (no disconnect for a 2 s stall)', pass: data.stalled_closes === 0, value: `${data.stalled_closes} closes` },
      { what: 'nobody lost the host', pass: data.host_changes === 0, value: `${data.host_changes} host changes` },
      { what: 'the stalled guest converged to the same track', pass: (afterResync ?? finalStalled)?.now_playing?.item_id === steadyGot.payload.now_playing.item_id, value: String((afterResync ?? finalStalled)?.now_playing?.item_id) },
    ]);
  } finally {
    clearInterval(pulse);
    for (const c of [host, stalled, steady]) c.Stop();
    await healToxics().catch(() => undefined);
  }
}

function sentinelPrimary(): string {
  return docker('exec', `${PROJECT}-sentinel-1-1`, 'sh', '-c', 'redis-cli -p 26379 --tls --cacert /run/secrets/redis_tls_ca --cert /run/secrets/redis_tls_server_cert --key /run/secrets/redis_tls_server_key --no-auth-warning --user jam-sentinel --pass "$(cat /run/secrets/redis_sentinel_password)" sentinel get-master-addr-by-name jam').split('\n')[0]!.trim();
}

/** 11.9.2: the Redis primary is killed mid-session; Sentinel promotes the replica. */
async function redisKill(): Promise<boolean> {
  const r = await room();
  const host = new ChaosClient(ws(EDGE), r, 'Host', r.host_token);
  const talker = new ChaosClient(ws(EDGE), r, 'Talker');
  const observer = new ChaosClient(ws(EDGE), r, 'Observer');
  let talk: NodeJS.Timeout | undefined;
  let killed: string | null = null;
  try {
    await host.Join();
    await talker.Join();
    await observer.Join();
    const primaryBefore = sentinelPrimary();
    // Static addresses (compose.yaml): .10 is the redis-primary container, .11 redis-replica; kill
    // whichever Sentinel calls primary right now (after one run, the roles have swapped).
    const victim = primaryBefore === '172.30.99.11' ? `${PROJECT}-redis-replica-1` : `${PROJECT}-redis-primary-1`;
    // A chat every 500 ms, numbered; we check every acknowledged one reached the observer.
    const sent: Array<{ seq: number; n: number; at: number }> = [];
    let n = 0;
    talk = setInterval(() => {
      const k = ++n;
      sent.push({ seq: talker.Send('chat', { text: `chaos ${k}` }), n: k, at: Date.now() });
    }, 500);
    await sleep(3000);
    const killAt = Date.now();
    killed = victim;
    docker('kill', victim);
    let promotedAt = 0;
    for (let i = 0; i < 60 && !promotedAt; i++) {
      await sleep(500);
      try {
        if (sentinelPrimary() !== primaryBefore) promotedAt = Date.now();
      } catch {
        // sentinel busy
      }
    }
    await sleep(8000);
    clearInterval(talk);
    docker('start', victim);
    killed = null;
    await sleep(4000);
    const acked = sent.filter((s) => talker.Reply(s.seq)?.type === 'ack');
    const failed = sent.filter((s) => talker.Reply(s.seq)?.type === 'error');
    const unanswered = sent.filter((s) => !talker.Reply(s.seq));
    const delivered = new Set(observer.Seen.filter((s) => s.type === 'chat_message').map((s) => s.payload.message.text));
    // The observer may have resynced instead of receiving a broadcast: the snapshot backfill counts too.
    observer.Send('resync', {});
    await sleep(800);
    for (const m of observer.LastSnapshot()?.recent_chat ?? []) delivered.add(m.text);
    const lost = acked.filter((s) => !delivered.has(`chaos ${s.n}`));
    const afterKill = acked.filter((s) => s.at > killAt).map((s) => talker.Reply(s.seq)!.at);
    const firstAckAfterKill = afterKill.length ? Math.min(...afterKill) - killAt : NaN;
    const lastBefore = Math.max(...acked.filter((s) => s.at <= killAt).map((s) => talker.Reply(s.seq)!.at));
    const ackGap = Number.isFinite(firstAckAfterKill) ? Math.min(...afterKill) - lastBefore : NaN;
    const probe = talker.Send('chat', { text: 'after recovery' });
    await sleep(1500);
    const data = {
      primary_before: primaryBefore, primary_after: sentinelPrimary(), killed: victim,
      promoted_after_ms: promotedAt ? promotedAt - killAt : null, longest_ack_gap_ms: ackGap, first_ack_after_kill_ms: firstAckAfterKill,
      sent: sent.length, acked: acked.length, errors: failed.length, unanswered: unanswered.length, acked_but_lost: lost.length,
      observer_gaps: observer.Gaps, talker_closes: talker.Closes.length, host_changes: observer.Seen.filter((s) => s.type === 'host_changed').length,
    };
    return finish('redis-kill', data, [
      { what: 'Sentinel promoted the replica', pass: promotedAt > 0, value: `${data.promoted_after_ms} ms after the kill` },
      { what: 'commands are answered again within 15 s', pass: ackGap < 15000, value: `longest gap between acks ${ackGap} ms` },
      { what: 'no acknowledged chat was lost', pass: lost.length === 0, value: `${lost.length} of ${acked.length}` },
      { what: 'the room works after recovery', pass: talker.Reply(probe)?.type === 'ack', value: String(talker.Reply(probe)?.type) },
      { what: 'nobody lost the host', pass: data.host_changes === 0, value: `${data.host_changes}` },
    ]);
  } finally {
    clearInterval(talk);
    for (const c of [host, talker, observer]) c.Stop();
    if (killed) {
      try {
        docker('start', killed);
      } catch (e) {
        console.log(`   could not restart ${killed}: ${String(e)}`);
      }
    }
  }
}

/**
 * The failover grace the stack's orchestrators run with: JAM_FAILOVER_GRACE_MS from the running
 * container's environment, else the server default (config.ts), never a number copied here.
 */
function failoverGraceMs(): number {
  try {
    const env = docker('inspect', '--format', '{{range .Config.Env}}{{println .}}{{end}}', `${PROJECT}-orchestrator-1-1`);
    const line = env.split('\n').find((l) => l.startsWith('JAM_FAILOVER_GRACE_MS='));
    const n = line ? Number(line.slice('JAM_FAILOVER_GRACE_MS='.length)) : NaN;
    if (Number.isSafeInteger(n) && n >= 0) return n;
  } catch {
    // container not inspectable: the default below
  }
  return defaultConfig().failoverGraceMs;
}

/** 11.9.3: the host's app is force-quit (TCP gone, no leave). */
async function hostQuit(): Promise<boolean> {
  const r = await room();
  const host = new ChaosClient(ws(EDGE), r, 'Host', r.host_token, false);
  const first = new ChaosClient(ws(EDGE), r, 'First guest');
  const second = new ChaosClient(ws(EDGE), r, 'Second guest');
  try {
    await host.Join();
    await first.Join();
    await second.Join();
    const grace = failoverGraceMs();
    const t0 = Date.now();
    host.Kill();
    const left = await until(() => second.Seen.find((s) => s.type === 'participant_left' && s.payload.participant_id === host.ParticipantId), 20000, 'participant_left');
    const changed = await until(() => second.Seen.find((s) => s.type === 'host_changed'), 20000, 'host_changed');
    const granted = await until(() => first.Seen.find((s) => s.type === 'host_granted'), 5000, 'host_granted');
    const seq = first.Send('rotate_join_token', {}); // host-only
    await sleep(800);
    const data = {
      left_after_ms: left.at - t0, failover_after_ms: changed.at - t0, new_host: changed.payload.host_id === first.ParticipantId ? 'earliest guest' : changed.payload.host_id,
      message: granted.payload.message, new_host_command: first.Reply(seq)?.payload?.code ?? first.Reply(seq)?.type, grace_ms: grace,
    };
    return finish('host-quit', data, [
      { what: 'others see the host leave at once (TCP reset)', pass: data.left_after_ms < 2000, value: `${data.left_after_ms} ms` },
      { what: `failover within grace (${grace} ms) + 2 s`, pass: data.failover_after_ms >= grace - 50 && data.failover_after_ms < grace + 2000, value: `${data.failover_after_ms} ms` },
      { what: 'the earliest guest is the new host and is told so', pass: data.new_host === 'earliest guest' && data.message === "You're the DJ now", value: `${data.new_host}, "${data.message}"` },
      { what: 'the new host has authority', pass: data.new_host_command === 'ack', value: String(data.new_host_command) },
    ]);
  } finally {
    for (const c of [host, first, second]) c.Stop();
  }
}

/** 11.9.4: a gateway is killed while the load harness runs; its clients reconnect through HAProxy. */
async function gatewayKill(): Promise<boolean> {
  const out = '/out/gateway-kill-load.json';
  const args = ['run', '--rm', '--name', 'jam-chaos-load', '--network', `${PROJECT}_public`, '--ulimit', 'nofile=100000:100000',
    '-e', 'JAM_LT_URL=http://haproxy:8080', '-e', `JAM_LT_ROOMS=${process.env['JAM_CHAOS_ROOMS'] ?? '40'}`, '-e', `JAM_LT_CLIENTS=${process.env['JAM_CHAOS_CLIENTS'] ?? '2000'}`,
    '-e', 'JAM_LT_RAMP_S=20', '-e', 'JAM_LT_STEADY_S=80', '-e', `JAM_LT_OUT=${out}`,
    '-v', `${root}:/app/server/jam:ro`, '-v', `${join(here, 'results')}:/out`, '-w', '/app/server/jam', NODE_IMAGE, 'node', 'loadtest/harness.ts'];
  const child = spawn('docker', args, { stdio: ['ignore', 'pipe', 'pipe'] });
  let log = '';
  child.stdout.on('data', (d: Buffer) => (log += d.toString()));
  child.stderr.on('data', (d: Buffer) => (log += d.toString()));
  const done = new Promise<number>((r) => child.on('close', (c) => r(c ?? 1)));
  let killed: string | null = null;
  let bHarnessDone = false;
  void done.then(() => (bHarnessDone = true));
  try {
    await sleep(45000); // ramp + 20 s of steady load
    // Kill the busiest gateway (rooms hash unevenly over a few gateways), as Prometheus sees it.
    let victim = `${PROJECT}-gateway-1-1`;
    try {
      const r = await fetch(`http://127.0.0.1:9090/api/v1/query?query=${encodeURIComponent('max by (instance) (jam_ws_connections{service="jam-gateway"})')}`);
      const rows = ((await r.json()) as { data: { result: Array<{ metric: { instance: string }; value: [number, string] }> } }).data.result;
      const top = rows.sort((a, b) => Number(b.value[1]) - Number(a.value[1]))[0];
      const m = top ? /^gateway-(\d)/.exec(top.metric.instance) : null;
      if (m) victim = `${PROJECT}-gateway-${m[1]}-1`;
    } catch {
      // Prometheus not reachable: keep gateway-1
    }
    const killAt = Date.now();
    killed = victim;
    docker('kill', victim);
    await sleep(20000);
    docker('start', victim);
    killed = null;
    await done;
    const rep = JSON.parse(readFileSync(join(here, 'results', 'gateway-kill-load.json'), 'utf8'));
    const st = rep.stats as Record<string, number>;
    const t = rep.totals as Record<string, any>;
    const sockets = rep.config.sockets as number;
    const data = {
      killed: victim, killed_at: new Date(killAt).toISOString(), sockets, joined: t.joined, unexpected_closes: t.unexpected_closes, reconnects: t.reconnects,
      reconnect_ms: { p50: st['reconnect_ms.p50'], p95: st['reconnect_ms.p95'], p99: st['reconnect_ms.p99'], max_bucket: st['reconnect_ms.p999'] },
      reconnected: t.samples.reconnect_ms, pulse_ms_p99: st['pulse_ms.p99'], snapshot_ms_p99: st['snapshot_ms.p99'], internal_error_ratio: st['internal_error_ratio'], errors: t.errors,
    };
    const reconnectedShare = t.dropped_clients > 0 ? t.recovered_clients / t.dropped_clients : 1;
    return finish('gateway-kill', { ...data, harness_log_tail: log.split('\n').slice(-16) }, [
      { what: 'the kill hit a real share of the clients', pass: t.dropped_clients > sockets * 0.15, value: `${t.dropped_clients} of ${sockets} clients dropped (${t.unexpected_closes} closes incl. failed retries)` },
      { what: 'every dropped client got back in (snapshot after reconnect)', pass: reconnectedShare >= 0.99, value: `${t.recovered_clients} of ${t.dropped_clients}` },
      { what: 'everyone was connected at the end', pass: t.connected_at_end >= sockets * 0.999, value: `${t.connected_at_end} of ${sockets}` },
      { what: 'reconnect p99 inside the 10 s open-loop window', pass: st['reconnect_ms.p99']! < 10000, value: `${st['reconnect_ms.p99']} ms` },
      { what: 'commands kept working (internal errors under 1%)', pass: st['internal_error_ratio']! < 0.01, value: `${(st['internal_error_ratio']! * 100).toFixed(3)} %` },
      { what: 'late-join snapshot p99 stayed under 1 s', pass: st['snapshot_ms.p99']! < 1000, value: `${st['snapshot_ms.p99']} ms` },
    ]);
  } finally {
    if (killed) {
      try {
        docker('start', killed);
      } catch (e) {
        console.log(`   could not restart ${killed}: ${String(e)}`);
      }
    }
    if (!bHarnessDone) {
      // Failed half way: stop the load container too (--rm removes it), not just our client.
      try {
        docker('kill', 'jam-chaos-load');
      } catch {
        // already gone
      }
      child.kill();
    }
  }
}

const all: Record<string, () => Promise<boolean>> = { blackhole, 'redis-kill': redisKill, 'host-quit': hostQuit, 'gateway-kill': gatewayKill };
const chosen = process.argv.slice(2).length ? process.argv.slice(2) : Object.keys(all);
let ok = true;
for (const name of chosen) {
  const fn = all[name];
  if (!fn) throw new Error(`unknown scenario ${name} (${Object.keys(all).join(', ')})`);
  try {
    ok = (await fn()) && ok;
  } catch (e) {
    ok = false;
    console.log(`\n== ${name}: ERROR ${String(e)}`);
  }
}
process.exit(ok ? 0 : 1);
