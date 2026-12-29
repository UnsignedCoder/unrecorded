/**
 * Prometheus metrics (11.6.1), one registry per server instance so tests can run several servers
 * in one process. The catalogue, with what each metric answers and which alert reads it, is in
 * JAM_OPERATIONS.md, "Metrics". Labels are closed sets (message types, results, reasons): never a
 * room id, participant id, IP or anything a client controls, so cardinality stays fixed.
 */
import promClient from 'prom-client';
import type { Counter, Gauge, Histogram, Registry } from 'prom-client';

const { Registry: RegistryClass, Counter: CounterClass, Gauge: GaugeClass, Histogram: HistogramClass, collectDefaultMetrics } = promClient;

/** Seconds buckets for request-style latencies (5 ms to 5 s). */
const LATENCY_BUCKETS = [0.005, 0.01, 0.025, 0.05, 0.1, 0.15, 0.25, 0.5, 1, 2.5, 5];
/** Seconds buckets for playhead drift and transition skew (5 ms to 2 s; Prometheus base units). */
const DRIFT_BUCKETS = [0.005, 0.01, 0.02, 0.03, 0.05, 0.075, 0.1, 0.15, 0.2, 0.3, 0.5, 1, 2];

/** Every Jam metric. Gateways and orchestrators register the same set; each fills its own part. */
export class JamMetrics {
  readonly Registry: Registry;
  readonly Role: string;

  // Gateway: traffic, saturation, errors.
  readonly WsConnections: Gauge;
  readonly WsConnects: Counter<'result'>;
  readonly WsCloses: Counter<'code'>;
  readonly FramesIn: Counter<'type'>;
  readonly FramesOut: Counter<'kind'>;
  readonly HandshakeSeconds: Histogram;
  readonly SnapshotSeconds: Histogram;
  readonly FanoutSeconds: Histogram<'kind'>;
  readonly SlowReaders: Counter;
  readonly Drains: Counter;

  // Orchestrator: rules and rooms.
  readonly RoomsActive: Gauge;
  readonly RoomsCreated: Counter;
  readonly RoomsClosed: Counter<'reason'>;
  readonly Commands: Counter<'type' | 'result'>;
  readonly CommandSeconds: Histogram<'type'>;
  readonly RateLimited: Counter<'what'>;
  readonly HostChanges: Counter<'reason'>;
  readonly FailoverSeconds: Histogram;
  readonly RestRequests: Counter<'route' | 'status'>;
  readonly FlagRefusals: Counter<'where'>;

  // Storage and the Bus.
  readonly RedisUp: Gauge<'conn'>;
  readonly RedisSeconds: Histogram<'conn'>;
  readonly RedisErrors: Counter<'conn' | 'kind'>;
  readonly BufferDepth: Gauge<'buffer'>;
  readonly BufferReplayed: Counter<'buffer'>;
  readonly BufferDropped: Counter<'buffer'>;
  readonly StaleReads: Counter;
  readonly Reconstructions: Counter<'source'>;
  readonly LockDegraded: Counter;
  readonly LockWaitSeconds: Histogram;
  readonly BusPublished: Counter<'topic'>;
  readonly BusUndelivered: Counter<'topic'>;
  readonly GatewaysReaped: Counter;

  // Client reports (11.6.4).
  readonly DriftSeconds: Histogram;
  readonly TransitionSkewSeconds: Histogram;
  readonly DriftReports: Counter<'result'>;

  // Persistence (11.3).
  readonly SummariesEmitted: Counter<'result'>;
  readonly SummariesWritten: Counter<'result'>;
  readonly PersistLagSeconds: Gauge;

  constructor(role: string, bDefaultMetrics = false) {
    this.Role = role;
    this.Registry = new RegistryClass();
    this.Registry.setDefaultLabels({ role });
    if (bDefaultMetrics) collectDefaultMetrics({ register: this.Registry, prefix: 'jam_process_' });
    const r = [this.Registry];
    const counter = <L extends string>(name: string, help: string, labelNames: L[] = []): Counter<L> => new CounterClass<L>({ name, help, labelNames, registers: r });
    const gauge = <L extends string>(name: string, help: string, labelNames: L[] = []): Gauge<L> => new GaugeClass<L>({ name, help, labelNames, registers: r });
    const hist = <L extends string>(name: string, help: string, buckets: number[], labelNames: L[] = []): Histogram<L> => new HistogramClass<L>({ name, help, buckets, labelNames, registers: r });

    this.WsConnections = gauge('jam_ws_connections', 'Open WebSocket connections on this gateway.');
    this.WsConnects = counter('jam_ws_connects_total', 'Upgrade attempts by result (accepted, capacity, draining).', ['result']);
    this.WsCloses = counter('jam_ws_closes_total', 'Closed sockets by close code.', ['code']);
    this.FramesIn = counter('jam_frames_in_total', 'Client frames by command type (invalid for frames that failed validation).', ['type']);
    this.FramesOut = counter('jam_frames_out_total', 'Frames sent by kind (state, volatile, private).', ['kind']);
    this.HandshakeSeconds = hist('jam_handshake_seconds', 'Socket open to welcome sent.', LATENCY_BUCKETS);
    this.SnapshotSeconds = hist('jam_snapshot_seconds', 'Signed hello received to state_snapshot sent (FR-11, SLO under 1 s).', LATENCY_BUCKETS);
    this.FanoutSeconds = hist('jam_fanout_seconds', 'Orchestrator publish to gateway send, per broadcast (state or volatile).', LATENCY_BUCKETS, ['kind']);
    this.SlowReaders = counter('jam_slow_readers_total', 'Sockets terminated for an unsent buffer over the cap.');
    this.Drains = counter('jam_drain_closes_total', 'Sockets closed with 1001 while the gateway drained for a deploy.');

    this.RoomsActive = gauge('jam_rooms_active', 'Rooms in the state store.');
    this.RoomsCreated = counter('jam_rooms_created_total', 'Rooms created (FR-01).');
    this.RoomsClosed = counter('jam_rooms_closed_total', 'Rooms closed by reason.', ['reason']);
    this.Commands = counter('jam_commands_total', 'Commands by type and result (ok, or the error code).', ['type', 'result']);
    this.CommandSeconds = hist('jam_command_seconds', 'Gateway receipt to the orchestrator finishing the command (includes the Bus hop and the store).', LATENCY_BUCKETS, ['type']);
    this.RateLimited = counter('jam_rate_limited_total', 'Token-bucket refusals by bucket.', ['what']);
    this.HostChanges = counter('jam_host_changes_total', 'host_changed by reason.', ['reason']);
    this.FailoverSeconds = hist('jam_failover_seconds', 'Host disconnect to host_changed (grace period included).', [0.5, 1, 2, 3, 4, 5, 6, 7, 8, 10, 15, 30]);
    this.RestRequests = counter('jam_rest_requests_total', 'REST requests by route and status.', ['route', 'status']);
    this.FlagRefusals = counter('jam_flag_refusals_total', 'CreateRoom or handshakes refused by jam_enabled / jam_region_enabled.', ['where']);

    this.RedisUp = gauge('jam_redis_up', '1 while the Redis connection is ready.', ['conn']);
    this.RedisSeconds = hist('jam_redis_command_seconds', 'Redis round trips (pipelines count once).', [0.0005, 0.001, 0.0025, 0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5], ['conn']);
    this.RedisErrors = counter('jam_redis_errors_total', 'Redis failures by kind (down, timeout, reply).', ['conn', 'kind']);
    this.BufferDepth = gauge('jam_wab_depth', 'Entries waiting in a local write-ahead buffer (11.4.1).', ['buffer']);
    this.BufferReplayed = counter('jam_wab_replayed_total', 'Buffered entries replayed in order after Redis came back.', ['buffer']);
    this.BufferDropped = counter('jam_wab_dropped_total', 'Buffered entries dropped (cap or age): clients recover through resync.', ['buffer']);
    this.StaleReads = counter('jam_stale_reads_total', 'Room reads served from the local copy while Redis was unreachable (at most 3 s old, 11.4.2).');
    this.Reconstructions = counter('jam_reconstructions_total', 'Rooms rebuilt after the store lost them, by source (local_copy, rollcall).', ['source']);
    this.LockDegraded = counter('jam_lock_degraded_total', 'Room locks taken locally only because Redis was unreachable.');
    this.LockWaitSeconds = hist('jam_lock_wait_seconds', 'Time to acquire the Redis room lease.', [0.0005, 0.001, 0.005, 0.01, 0.05, 0.1, 0.5, 1, 2]);
    this.BusPublished = counter('jam_bus_published_total', 'Bus messages published by topic.', ['topic']);
    this.BusUndelivered = counter('jam_bus_undelivered_total', 'Bus messages no subscriber received (Redis PUBLISH returned 0).', ['topic']);
    this.GatewaysReaped = counter('jam_gateways_reaped_total', 'Dead gateways whose participants were marked disconnected.');

    // Seconds, not ms (Prometheus base units): renamed from jam_playhead_drift_ms / jam_transition_skew_ms.
    this.DriftSeconds = hist('jam_playhead_drift_seconds', 'Absolute playhead drift reported by clients (11.6.4; SLO p95 under 0.3 s, aim 0.05).', DRIFT_BUCKETS);
    this.TransitionSkewSeconds = hist('jam_transition_skew_seconds', 'Absolute difference between a scheduled start and when the client applied it.', DRIFT_BUCKETS);
    this.DriftReports = counter('jam_drift_reports_total', 'Drift report requests by result.', ['result']);

    this.SummariesEmitted = counter('jam_summaries_emitted_total', 'End-of-room summaries handed to the sink, by result.', ['result']);
    this.SummariesWritten = counter('jam_summaries_written_total', 'Summaries the persistence worker wrote to Postgres, by result.', ['result']);
    this.PersistLagSeconds = gauge('jam_persist_lag_seconds', 'Age of the oldest summary the worker has not written yet.');
  }

  /** Prometheus text exposition. */
  async Text(): Promise<{ contentType: string; body: string }> {
    return { contentType: this.Registry.contentType, body: await this.Registry.metrics() };
  }
}
