# Jam server

> **When to read this:** working in `server/jam` (orchestrator, gateway, Bus, StateStore), its FR integration tests, or the Redis/Postgres scale-out.

**Status:** Planned (Phase 10). Scale-out to the full doc architecture is Phase 11.

## Modules

```mermaid
flowchart LR
    C1["clients<br/>WebSocket"] <--> GW
    R["REST clients"] --> OR
    subgraph P10["Phase 10: one process"]
        GW["gateway/<br/>sockets, per-room seq, fan-out"]
        OR["orchestrator/<br/>authority, validation, queue rules"]
        BUS{{"Bus interface<br/>in-process"}}
        SS{{"StateStore interface<br/>in-memory"}}
        GW <--> BUS <--> OR
        OR --> SS
    end
```

```mermaid
flowchart LR
    C["clients"] --> LB["load balancer<br/>consistent hash on session_id"]
    LB --> GW1["jam-gateway"] & GW2["jam-gateway"]
    GW1 & GW2 <--> RB[("Redis Bus<br/>Pub/Sub per room")]
    RB <--> OR["jam-orchestrator<br/>stateless"]
    OR --> RS[("Redis state<br/>meta, queue, participants,<br/>playhead")]
    OR --> PW["persistence worker"] --> PG[("Postgres<br/>room summaries")]
```

The second diagram is Phase 11. Business logic doesn't change: only the `Bus` and `StateStore` implementations are swapped.

## Design decisions

- **TypeScript on Node with uWebSockets.js**, tests with vitest.
- Modules mirror the doc's split from day one: `orchestrator/` and `gateway/` talk only through `Bus`.
- Queue: anyone adds (FR-04); host-only remove, reorder, skip, pause (FR-05); **200-track cap** (FR-13).
- Failover after a **5s grace** to the earliest joiner (FR-09). Rooms expire after **24h idle** (FR-10). Snapshot **within 1s** for late joiners (FR-11).
- Each FR-01…FR-15 gets an integration test with real WS/REST clients, **no mocks** (doc §17).

## Redis layout (Phase 11, doc §12.1)

| Key | Type | Notes |
|---|---|---|
| `jam:{id}:meta` | hash | TTL refreshed on every mutation |
| `jam:{id}:queue` | sorted set | |
| `jam:{id}:participants` | set + join-ts hash | earliest joiner for failover |
| playhead | string | 2s TTL |
| per-room channel | Pub/Sub | fan-out between gateways |

Queue changes and host transfer are **write-then-broadcast**.

## Tasks (from the plan)

- [ ] 10.2.1 orchestrator / gateway / `Bus` (in-process)
- [ ] 10.2.2 `StateStore` in-memory
- [ ] 10.2.3 Single process runs both
- [ ] 10.4.1–10.4.9 FR-01…FR-15 with integration tests
- [ ] 11.1 Split into deployables, Redis Bus
- [ ] 11.2 Redis keys (table above)
- [ ] 11.3 Postgres: doc §8 schema, monthly partitions, rollup reactions, persistence worker, node-pg-migrate
- [ ] 11.4 Resilience: fail-fast writes + local write-ahead buffer replayed in order, stale-but-served snapshots (≤3s), minimal state reconstruction on shard loss

## Open questions / to fill in during implementation

- uWebSockets.js version and how it passes the dependency security gate (native binary provenance).
- Where the 50-message chat backfill lives in Phase 10 (in-memory ring per room?).
- Write-ahead buffer size and replay ordering guarantees.
