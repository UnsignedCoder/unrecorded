/**
 * The SLO table the load test asserts (11.8). The design doc's §5 table is not in the repository,
 * so this is our reading of the targets the docs state (FR-11 snapshot within 1 s, drift p95 under
 * 300 ms, failover within grace + 2 s) plus latency budgets that keep those reachable; JAM_OPERATIONS.md
 * holds the same table with the last measured values.
 */

/** One SLO: a measured statistic compared with a limit. */
export interface Slo {
  id: string;
  what: string;
  /** Statistic name in the results (see harness.ts). */
  stat: string;
  op: '<' | '>=';
  limit: number;
  unit: string;
}

export const SLOS: Slo[] = [
  { id: 'S1', what: 'Late-join snapshot (hello to state_snapshot), p99', stat: 'snapshot_ms.p99', op: '<', limit: 1000, unit: 'ms' },
  { id: 'S2', what: 'Host pulse to guests, end to end, p95', stat: 'pulse_ms.p95', op: '<', limit: 150, unit: 'ms' },
  { id: 'S3', what: 'Host pulse to guests, end to end, p99', stat: 'pulse_ms.p99', op: '<', limit: 300, unit: 'ms' },
  { id: 'S4', what: 'Chat fan-out, end to end, p95', stat: 'chat_ms.p95', op: '<', limit: 250, unit: 'ms' },
  { id: 'S5', what: 'Command ack (chat, queue_add), p99', stat: 'ack_ms.p99', op: '<', limit: 250, unit: 'ms' },
  { id: 'S6', what: 'Track transitions delivered before their scheduled start', stat: 'transition_on_time_ratio', op: '>=', limit: 0.999, unit: 'ratio' },
  { id: 'S7', what: 'Clients joined successfully', stat: 'join_success_ratio', op: '>=', limit: 0.999, unit: 'ratio' },
  { id: 'S8', what: 'Unexpected disconnects per client', stat: 'unexpected_close_ratio', op: '<', limit: 0.001, unit: 'ratio' },
  { id: 'S9', what: 'Clients that saw a seq gap (forced resync)', stat: 'seq_gap_ratio', op: '<', limit: 0.001, unit: 'ratio' },
  { id: 'S10', what: 'Commands answered with internal errors', stat: 'internal_error_ratio', op: '<', limit: 0.001, unit: 'ratio' },
];
