# Jam server

> **When to read this:** working in `server/jam` (orchestrator, gateway, Bus, StateStore), its FR integration tests, or the Redis/Postgres scale-out.

**Status:** Phase 10 single node implemented (10.2, 10.4, server side of 10.5; 2026-11-26). Scale-out to the full doc architecture is Phase 11. Wire format: [JAM_PROTOCOL.md](JAM_PROTOCOL.md). Deploying: [JAM_OPERATIONS.md](JAM_OPERATIONS.md).

## Modules

```mermaid
flowchart LR
    C1["clients<br/>WebSocket"] <--> EDGE
    R["REST clients"] --> EDGE
    subgraph P10["Phase 10: one process (server.ts)"]
        EDGE["HTTP edge<br/>Origin allowlist, per-IP buckets,<br/>size caps, timeouts, no CORS"]
        EDGE -- "upgrade /v1/rooms/{id}/ws" --> GW
        EDGE -- "/v1/..., /meta" --> OR
        GW["gateway/<br/>challenge + Ed25519 check, pings,<br/>per-room seq, fan-out, heartbeats"]
        OR["orchestrator/<br/>authority, validation, queue rules,<br/>failover + expiry timers, rate limits"]
        BUS{{"Bus<br/>InProcessBus (FIFO, async)"}}
        SS{{"StateStore<br/>InMemoryStateStore"}}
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

The second diagram is Phase 11. Business logic doesn't change: only the `Bus` and `StateStore` implementations are swapped (ADR-0067).

## Layout

| Path | What |
|---|---|
| `src/main.ts` | entry point: `node src/main.ts` (no build step, ADR-0064); `env.ts` first |
| `src/server.ts` | `startJamServer(config)`: HTTP routing, REST handlers, edge limits; wires everything |
| `src/config.ts` | every limit and timer; `JAM_*` environment variables |
| `src/clock.ts` | server time (monotonic, epoch-anchored), raw wall and monotonic clocks |
| `src/bus/` | `Bus` interface + message types, `InProcessBus` |
| `src/store/` | `StateStore` interface + records, `InMemoryStateStore` |
| `src/orchestrator/` | `Orchestrator` (all room rules), `identity.ts` (text cleaning, image-host allowlist) |
| `src/gateway/` | `Gateway` (sockets, handshake, seq, fan-out) |
| `src/protocol/` | `Protocol` (loads the schemas), `validator.ts` (our JSON Schema subset, ADR-0065) |
| `src/util/` | token buckets, per-room lock, crypto helpers, log |
| `test/` | `unit/`, `fr/` (one file per FR group), `security.test.ts`, `helpers.ts` |

## How a command flows

```mermaid
sequenceDiagram
    autonumber
    participant C as Client
    participant GW as Gateway
    participant B as Bus
    participant OR as Orchestrator
    participant SS as StateStore
    C->>GW: frame
    GW->>GW: frame budget, size cap, schema (envelope + payload)
    GW->>B: command {connId, participantId, message}
    B->>OR: (FIFO, async)
    OR->>OR: room lock (FIFO per room)
    OR->>SS: GetRoom
    OR->>OR: authority, rate limit, rule
    OR->>SS: PutRoom (write)
    OR->>B: broadcast / private (then broadcast)
    B->>GW: deliver in order
    GW->>GW: seq + 1 for state broadcasts
    GW-->>C: ack + events
```

## Design decisions

- **TypeScript on Node with `ws`**, tests with `node:test` (ADR-0064: uWebSockets.js failed the dependency gate). One runtime dependency.
- Modules mirror the doc's split from day one: `orchestrator/` and `gateway/` talk only through `Bus`. REST handlers call the orchestrator directly (REST is the orchestrator's API), and their events still leave over the Bus.
- **Write-then-broadcast** under a per-room FIFO lock: no two commands for one room interleave across the async store.
- Queue: anyone adds (FR-04); host-only remove, reorder, skip, pause (FR-05); **200-track cap** (FR-13). The current item is separate from the queue (`now_playing`); skip moves the queue head into it.
- Failover after a **5 s grace** to the earliest joiner still connected (FR-09); earliest means the first time that key joined the room, kept across reconnects. A host that leaves hands over immediately. Rooms expire after **24 h without an accepted command** (FR-10), host pulses included, so a room that is playing never expires. Snapshot **within 1 s** for late joiners (FR-11: measured in tests at a few ms on loopback).
- The **50-message chat backfill** is a ring in the room record, sent inside every `state_snapshot`.
- Reactions are aggregated per room over a 250 ms window into one `reaction_burst`.
- Each FR has integration tests with real WS/REST clients, **no mocks** (doc §17). All timers are configurable, so the tests run the production logic with short timers.

## Configuration

| Variable | Default | Meaning |
|---|---|---|
| `JAM_HOST` | `127.0.0.1` (`0.0.0.0` in the image) | bind address |
| `JAM_PORT` | `8787` | port |
| `JAM_ALLOWED_ORIGINS` | empty | comma-separated https origins allowed to connect from a browser (the future Connect PWA). Requests without `Origin` (native clients) always pass |
| `JAM_TRUST_PROXY` | off | `1` = take the client IP from the last `X-Forwarded-For` entry (only behind your own reverse proxy) |
| `JAM_FAILOVER_GRACE_MS` | 5000 | FR-09 |
| `JAM_IDLE_TTL_MS` | 86400000 | FR-10 |
| `JAM_SWEEP_INTERVAL_MS` | 60000 | idle sweeper period |
| `JAM_TRANSITION_LEAD_MS` | 750 | scheduled-start lead (≥ 500) |
| `JAM_LOG_LEVEL` | info | debug, info, warn, error |

Other limits (see `config.ts`): 16 KiB frames and bodies, 50 participants per room, 1,000 rooms, 20 sockets per IP, 5,000 sockets total, 1 MiB unsent buffer per socket, heartbeat every 15 s, 10 s handshake, 10 s headers / 15 s request timeouts.

## Redis layout (Phase 11, doc §12.1)

| Key | Type | Notes |
|---|---|---|
| `jam:{id}:meta` | hash | TTL refreshed on every mutation |
| `jam:{id}:queue` | sorted set | |
| `jam:{id}:participants` | set + join-ts hash | earliest joiner for failover |
| playhead | string | 2 s TTL |
| per-room channel | Pub/Sub | fan-out between gateways |

Queue changes and host transfer are **write-then-broadcast**.

## Tasks (from the plan)

- [x] 10.2.1 orchestrator / gateway / `Bus` (in-process)
- [x] 10.2.2 `StateStore` in-memory
- [x] 10.2.3 Single process runs both
- [x] 10.4.1–10.4.9 FR-01…FR-15 with integration tests (server side; the client half lands with 10.6/10.7)
- [ ] 11.1 Split into deployables, Redis Bus
- [ ] 11.2 Redis keys (table above)
- [ ] 11.3 Postgres: doc §8 schema, monthly partitions, rollup reactions, persistence worker, node-pg-migrate
- [ ] 11.4 Resilience: fail-fast writes + local write-ahead buffer replayed in order, stale-but-served snapshots (≤3s), minimal state reconstruction on shard loss

## FR coverage

| FR | What | Tests (`server/jam/test/fr/`) |
|---|---|---|
| FR-01 | create a room | `fr01-03`: separate 128-bit ids |
| FR-02 | join by link | `fr01-03`: resolve, 404s, wrong token |
| FR-03 | join, presence | `fr01-03`: host claim, participants, replacement, handshake failures, capacity |
| FR-04 | anyone adds | `fr04-05-13`: WS and REST, cleaning |
| FR-05 | host-only remove, reorder, skip, pause | `fr04-05-13`: forbidden for guests, idempotent skip, REST |
| FR-06 | playback fan-out | `fr06-08`: play, seek, pause, pulses |
| FR-07 | reactions | `fr06-08`: aggregation, 10 / 3 per s |
| FR-08 | chat + backfill | `fr06-08`: cleaning, 5 / 1 per s, last 50 |
| FR-09 | failover | `fr09-12`: grace, earliest joiner, return in time, empty room |
| FR-10 | idle expiry | `fr09-12`: closes, activity keeps alive |
| FR-11 | late-join snapshot | `fr09-12`: under 1 s, full state |
| FR-12 | leave | `fr09-12`: guest and host |
| FR-13 | 200 cap | `fr04-05-13` |
| FR-14 | kick, no rejoin | `fr14-15`: denylist, rotation |
| FR-15 | GET /meta | `fr14-15` |

FR numbering follows the roadmap's grouping; the design doc with the original FR text is not in the repository.

## Open questions

- Write-ahead buffer size and replay ordering guarantees (Phase 11).
- Where the timers go in Phase 11 (Redis key-expiry notifications vs a leader).
- Whether `/meta` should report load (rooms, sockets) once there is an operator view; today it reports nothing about rooms on purpose.
