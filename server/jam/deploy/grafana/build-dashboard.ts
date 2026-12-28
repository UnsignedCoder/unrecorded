/**
 * Generates deploy/grafana/dashboards/jam.json (11.6.2): the five golden signals (traffic,
 * latency, errors, saturation, availability) plus playhead drift. Run after changing a panel:
 *   node deploy/grafana/build-dashboard.ts
 */
import { writeFileSync, mkdirSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';

type Target = { expr: string; legendFormat: string };
interface Panel { title: string; unit: string; targets: Target[]; thresholds?: number[]; type?: string; desc: string }

const q = (expr: string, legendFormat: string): Target => ({ expr, legendFormat });
const p = (quantile: number, metric: string, by = ''): string => `histogram_quantile(${quantile}, sum by (le${by ? `, ${by}` : ''}) (rate(${metric}_bucket[2m])))`;

const rows: Array<{ title: string; panels: Panel[] }> = [
  { title: 'Traffic', panels: [
    { title: 'Open sockets', unit: 'short', desc: 'Per gateway.', targets: [q('sum by (instance) (jam_ws_connections)', '{{instance}}')] },
    { title: 'Commands per second', unit: 'ops', desc: 'By command type.', targets: [q('sum by (type) (rate(jam_commands_total[1m]))', '{{type}}')] },
    { title: 'Frames out per second', unit: 'ops', desc: 'State, volatile and private frames written to sockets.', targets: [q('sum by (kind) (rate(jam_frames_out_total[1m]))', '{{kind}}')] },
    { title: 'Rooms', unit: 'short', desc: 'Rooms in Redis; created and closed per minute.', targets: [q('max(jam_rooms_active)', 'active'), q('sum(rate(jam_rooms_created_total[5m]))*60', 'created/min'), q('sum(rate(jam_rooms_closed_total[5m]))*60', 'closed/min')] },
  ] },
  { title: 'Latency', panels: [
    { title: 'Late-join snapshot (FR-11)', unit: 's', desc: 'Signed hello to state_snapshot. SLO p99 under 1 s.', thresholds: [1], targets: [q(p(0.5, 'jam_snapshot_seconds'), 'p50'), q(p(0.99, 'jam_snapshot_seconds'), 'p99')] },
    { title: 'Fan-out', unit: 's', desc: 'Orchestrator publish to gateway send. SLO volatile p95 under 150 ms, p99 under 300 ms.', thresholds: [0.15, 0.3], targets: [q(p(0.95, 'jam_fanout_seconds', 'kind'), 'p95 {{kind}}'), q(p(0.99, 'jam_fanout_seconds', 'kind'), 'p99 {{kind}}')] },
    { title: 'Commands', unit: 's', desc: 'Gateway receipt to the orchestrator finishing. SLO p99 under 250 ms.', thresholds: [0.25], targets: [q(p(0.99, 'jam_command_seconds', 'type'), 'p99 {{type}}')] },
    { title: 'Failover', unit: 's', desc: 'Host disconnect to host_changed, grace included. Target grace + 2 s.', thresholds: [7], targets: [q(p(0.95, 'jam_failover_seconds'), 'p95')] },
  ] },
  { title: 'Errors', panels: [
    { title: 'Command errors', unit: 'ops', desc: 'Non-ok results by code (internal is ours, the rest are the client\'s).', targets: [q('sum by (result) (rate(jam_commands_total{result!="ok"}[2m]))', '{{result}}')] },
    { title: 'Socket closes by code', unit: 'ops', desc: '4001 handshake, 4008 flood, 1001 drain, 4004 room closed.', targets: [q('sum by (code) (rate(jam_ws_closes_total[2m]))', '{{code}}')] },
    { title: 'REST 4xx/5xx', unit: 'ops', desc: 'By route and status.', targets: [q('sum by (route, status) (rate(jam_rest_requests_total{status=~"4..|5.."}[2m]))', '{{route}} {{status}}')] },
    { title: 'Rate limited and flag refusals', unit: 'ops', desc: 'Token buckets and kill switches.', targets: [q('sum by (what) (rate(jam_rate_limited_total[2m]))', '{{what}}'), q('sum by (where) (rate(jam_flag_refusals_total[2m]))', 'flag {{where}}')] },
  ] },
  { title: 'Saturation', panels: [
    { title: 'Event loop lag p99', unit: 's', desc: 'Per process. Warning above 100 ms.', thresholds: [0.1], targets: [q('max by (instance) (jam_process_nodejs_eventloop_lag_p99_seconds)', '{{instance}}')] },
    { title: 'Redis round trip p99', unit: 's', desc: 'Per connection kind.', targets: [q(p(0.99, 'jam_redis_command_seconds', 'conn'), '{{conn}}')] },
    { title: 'Write-ahead buffers', unit: 'short', desc: 'Entries waiting for Redis; dropped entries.', targets: [q('sum by (buffer) (jam_wab_depth)', 'depth {{buffer}}'), q('sum by (buffer) (increase(jam_wab_dropped_total[5m]))', 'dropped {{buffer}}')] },
    { title: 'Resident memory', unit: 'bytes', desc: 'Per process.', targets: [q('max by (instance) (jam_process_process_resident_memory_bytes)', '{{instance}}')] },
  ] },
  { title: 'Availability', panels: [
    { title: 'Instances up', unit: 'short', desc: 'Scrape health per service.', targets: [q('sum by (service) (up{job="jam"})', '{{service}}')] },
    { title: 'Redis connected', unit: 'short', desc: '1 = ready.', targets: [q('min by (instance, conn) (jam_redis_up)', '{{instance}} {{conn}}')] },
    { title: 'Upgrades accepted', unit: 'percentunit', desc: 'Accepted / all upgrade attempts.', targets: [q('sum(rate(jam_ws_connects_total{result="accepted"}[5m])) / clamp_min(sum(rate(jam_ws_connects_total[5m])), 1e-9)', 'accepted')] },
    { title: 'Degraded operation', unit: 'short', desc: 'Stale reads, local-only locks, rebuilds, reaped gateways (15 m).', targets: [q('sum(increase(jam_stale_reads_total[15m]))', 'stale reads'), q('sum(increase(jam_lock_degraded_total[15m]))', 'local locks'), q('sum by (source) (increase(jam_reconstructions_total[15m]))', 'rebuilt {{source}}'), q('sum(increase(jam_gateways_reaped_total[15m]))', 'gateways reaped')] },
  ] },
  { title: 'Playhead drift', panels: [
    { title: 'Client-reported drift', unit: 's', desc: 'From POST /drift. SLO p95 under 300 ms, aim under 50 ms.', thresholds: [0.05, 0.3], targets: [q(p(0.5, 'jam_playhead_drift_seconds'), 'p50'), q(p(0.95, 'jam_playhead_drift_seconds'), 'p95')] },
    { title: 'Transition skew', unit: 's', desc: 'Scheduled start vs when the client applied it.', thresholds: [0.05, 0.3], targets: [q(p(0.5, 'jam_transition_skew_seconds'), 'p50'), q(p(0.95, 'jam_transition_skew_seconds'), 'p95')] },
    { title: 'Drift distribution', unit: 'short', type: 'heatmap', desc: 'Reports per bucket.', targets: [q('sum by (le) (increase(jam_playhead_drift_seconds_bucket[1m]))', '{{le}}')] },
    { title: 'Drift reports', unit: 'ops', desc: 'By result.', targets: [q('sum by (result) (rate(jam_drift_reports_total[2m]))', '{{result}}')] },
  ] },
];

let id = 1;
let y = 0;
const panels: unknown[] = [];
for (const row of rows) {
  panels.push({ id: id++, type: 'row', title: row.title, collapsed: false, gridPos: { h: 1, w: 24, x: 0, y: y++ }, panels: [] });
  row.panels.forEach((pn, i) => {
    const steps = [{ color: 'green', value: null }, ...(pn.thresholds ?? []).map((v, k) => ({ color: k === (pn.thresholds!.length - 1) ? 'red' : 'orange', value: v }))];
    panels.push({
      id: id++,
      type: pn.type ?? 'timeseries',
      title: pn.title,
      description: pn.desc,
      datasource: { type: 'prometheus', uid: 'jam-prometheus' },
      gridPos: { h: 8, w: 6, x: i * 6, y },
      fieldConfig: { defaults: { unit: pn.unit, thresholds: { mode: 'absolute', steps }, custom: pn.thresholds ? { thresholdsStyle: { mode: 'line' } } : {} }, overrides: [] },
      options: { legend: { displayMode: 'list', placement: 'bottom' }, tooltip: { mode: 'multi' } },
      targets: pn.targets.map((t, k) => ({ refId: String.fromCharCode(65 + k), expr: t.expr, legendFormat: t.legendFormat, datasource: { type: 'prometheus', uid: 'jam-prometheus' } })),
    });
  });
  y += 8;
}

const dashboard = {
  uid: 'unrecorded-jam',
  title: 'Unrecorded Jam',
  description: 'Five golden signals plus playhead drift (JAM_OPERATIONS.md, Observability).',
  tags: ['jam'],
  timezone: 'browser',
  schemaVersion: 39,
  version: 1,
  refresh: '10s',
  time: { from: 'now-1h', to: 'now' },
  panels,
};

const out = join(dirname(fileURLToPath(import.meta.url)), 'dashboards', 'jam.json');
mkdirSync(dirname(out), { recursive: true });
writeFileSync(out, `${JSON.stringify(dashboard, null, 2)}\n`);
console.log(`wrote ${out} (${panels.length} panels)`);
