# Jam server

> **When to read this:** working in `server/jam` (orchestrator, gateway, Bus, StateStore), its FR integration tests, or the Redis/Postgres scale-out.

**Status:** Phase 10 single node (2026-11-26) and **Phase 11 scale-out implemented (2026-11-27)**: separate `jam-gateway`, `jam-orchestrator` and `jam-persist` deployables on Redis (Sentinel) and Postgres, behind HAProxy; the single process still runs unchanged. Wire format: [JAM_PROTOCOL.md](JAM_PROTOCOL.md) (unchanged, plus the optional `POST /v1/rooms/{id}/drift`). Deploying, load and chaos results: [JAM_OPERATIONS.md](JAM_OPERATIONS.md).

![Animated: a command goes client, HAProxy, gateway, Redis, owner orchestrator; its events come back through Redis to every gateway with a socket in the room](../diagrams/jam-scale-out.svg)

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
    C["clients"] --> LB["HAProxy<br/>balance uri depth 3,<br/>hash-type consistent"]
    LB -- "/v1/rooms/{id}/ws" --> GW1["jam-gateway"] & GW2["jam-gateway"]
    LB -- "REST, /meta" --> OR1["jam-orchestrator"] & OR2["jam-orchestrator"]
    GW1 & GW2 -- "jam:orch:{owner}<br/>(rendezvous hash)" --> RB[("Redis Pub/Sub<br/>(mutual TLS, ADR-0176)")]
    RB -- "jam:room:{id}" --> GW1 & GW2
    OR1 & OR2 <--> RB
    OR1 & OR2 --> RS[("Redis state<br/>meta, queue, participants,<br/>join-ts, playhead, timers, lease")]
    OR1 & OR2 -- "XADD jam:summaries" --> RS
    PW["jam-persist"] -- "XREADGROUP" --> RS
    PW --> PG[("Postgres<br/>monthly partitions")]
    SEN["3 Sentinels"] -. "primary address" .-> GW1 & OR1 & PW
```

The second diagram is Phase 11 (ADR-0090 to ADR-0096). Business logic didn't change: the orchestrator runs the same rules over a `RedisBus`, a `RedisStateStore`, a Redis room lease and shared timers instead of the in-process ones.

## Phase 11 command path

```mermaid
sequenceDiagram
    autonumber
    participant C as Client
    participant GW as Gateway (any)
    participant R as Redis
    participant OR as Owner orchestrator
    participant GW2 as Other gateways in the room
    C->>GW: frame (validated)
    GW->>R: PUBLISH jam:orch:{owner} (rendezvous over live orchestrators)
    R-->>OR: command
    OR->>R: SET jam:{id}:lock NX PX 2000
    OR->>R: HGET meta ver (local copy if unchanged)
    OR->>OR: rules, outbox, seq + 1 per state event
    OR->>R: MULTI ... EXEC (only changed parts)
    OR->>R: PUBLISH jam:room:{id} (outbox, in order)
    OR->>R: release lease
    R-->>GW: events for the room
    R-->>GW2: same events
    GW-->>C: ack + events (seq from the orchestrator)
```

If Redis fails mid-way, the write lands in the write-ahead buffer, the room keeps working from the local copy, and buffered writes and events replay in order on reconnect (ADR-0093).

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
| `test/` | `unit/`, `fr/` (one file per FR group), `security.test.ts`, `phase11-single.test.ts`, `split/` (topology, Redis and Postgres tests, `run.ts`), `helpers.ts` |
| `src/roles.ts`, `src/gateway-main.ts`, `src/orchestrator-main.ts`, `src/persist-main.ts` | Phase 11 deployables (same image, different command) |
| `src/http/Edge.ts` | the HTTP edge every role runs; the internal `/metrics` listener |
| `src/redis/` | our RESP2 client (ADR-0092; TLS: ADR-0176), the write-ahead buffer |
| `src/bus/RedisBus.ts`, `src/store/RedisStateStore.ts` | Phase 11 `Bus` and `StateStore` |
| `src/cluster/` | membership and rendezvous hashing, room lease, shared timers, gateway reaper, flag source, summary sink |
| `src/persist/` | summaries, Postgres writer, migration runner, stream worker; `db/` holds migrations and the role init script |
| `src/metrics/`, `src/flags/` | prom-client registry (11.6), kill switches (11.7.1) |
| `deploy/`, `loadtest/`, `chaos/` | compose stacks and configs, the load harness, the chaos scenarios |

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
    GW->>GW: frame with the seq the orchestrator stamped (ADR-0090)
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
- **Link rotation keeps out new keys only** (M10-46, ADR-0175): the room remembers each admitted key with the hash of the link it used (`admitted`, 500 entries, part of the room record in both stores and in roll-call replies), so a guest who drops after a rotation reconnects with its old link. Kick drops the key from that set as well as denylisting it. Flow: JAM_PROTOCOL.md, "Which link admits whom".
- Each FR has integration tests with real WS/REST clients, **no mocks** (doc §17). All timers are configurable, so the tests run the production logic with short timers.

## Configuration

Unknown values fail startup. Switches (`JAM_TRUST_PROXY`, `JAM_ENABLED`, `JAM_REGION_ENABLED`, `JAM_CONNECT_ENABLED`, `JAM_REDIS_TLS`) take exactly `1` or `0`; empty or unset means the default, and anything else (`true`, `off`, …) stops the server. Until code review batch 4, `JAM_ENABLED=false` meant on and `JAM_TRUST_PROXY=true` meant off. In the `jam:flags` hash, which can't stop a running server, a value other than `1` or `0` counts as off and is logged once (`flags.invalid_value`). While Redis is down, the flags are read again once per cache time (2 s), by one request at a time, and the last known values stay in force.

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
| `JAM_SERVER_KEY_FILE` | none | the server's Ed25519 identity key (PKCS#8 PEM) for server authentication (ADR-0190); a set but unreadable file stops startup. Without it, `/v1/server-auth` is 404 and `server_auth` closes 4001, so clients that pinned a key refuse the server |
| `JAM_SERVER_ID` | `JAM_REGION` | the id signed into every proof (`eu-1`, `us-1`) |
| `JAM_TLS_CERT_DIR` | none | the TLS front end's certificate folder, read-only (Caddy's `certificates`); the SHA-256 of each `*.crt` leaf goes into the proofs (rescanned every 30 s, a replaced certificate stays listed for 24 h) |

Other limits (see `config.ts`): 16 KiB frames and bodies, 50 participants per room, 1,000 rooms, 20 sockets per IP, 5,000 sockets total, 1 MiB unsent buffer per socket, heartbeat every 15 s, 10 s handshake, 10 s headers / 15 s request timeouts.

Phase 11 adds:

| Variable | Default | Meaning |
|---|---|---|
| `JAM_REDIS_HOST` / `JAM_REDIS_PORT` / `JAM_REDIS_DB` | 127.0.0.1 / 6379 / 0 | Redis without Sentinel |
| `JAM_REDIS_SENTINELS`, `JAM_REDIS_MASTER_NAME` | none, `jam` | `host:port,...`; overrides host/port |
| `JAM_REDIS_USERNAME`, `JAM_REDIS_PASSWORD` or `_FILE` | none | ACL user (`jam` in the stacks) |
| `JAM_REDIS_SENTINEL_USERNAME`, `JAM_REDIS_SENTINEL_PASSWORD` or `_FILE` | none | Sentinel's own ACL user |
| `JAM_REDIS_COMMAND_TIMEOUT_MS` | 500 | fail-fast timeout (ADR-0093) |
| `JAM_REDIS_TLS`, `JAM_REDIS_SENTINEL_TLS`, `JAM_REDIS_TLS_CA_FILE`, `_CERT_FILE`, `_KEY_FILE`, `_SERVERNAME` | on in production, off locally | TLS (and mTLS) to Redis and the Sentinels, M11-26, ADR-0176; full table in JAM_OPERATIONS.md, "Redis TLS" |
| `JAM_PG_HOST` / `PORT` / `DATABASE` / `SSL` | 127.0.0.1 / 5432 / jam / verify-full | persistence worker and migrations; `SSL=off` only on one host |
| `JAM_PG_<ROLE>_PASSWORD` or `_FILE` | none | `MIGRATOR`, `WRITER`, `READER` |
| `JAM_METRICS_HOST`, `JAM_METRICS_PORT` | 127.0.0.1, off | internal `/metrics` listener (9100 in the stacks) |
| `JAM_REGION`, `JAM_ENABLED`, `JAM_REGION_ENABLED` | local, 1, 1 | flags (ADR-0095); `jam:flags` overrides at runtime |
| `JAM_DRAIN_WINDOW_MS` | 20000 | gateway drain on SIGTERM |
| `JAM_MAX_CONNECTIONS_PER_IP`, `JAM_MAX_CONNECTIONS`, `JAM_MAX_ROOMS`, `JAM_REST_BUCKET`, `JAM_CREATE_ROOM_BUCKET` | as above | capacity knobs, raised only for the load test |


**Unrecorded Connect (ADR-0200, docs/jam/CONNECT.md):** `JAM_CONNECT_ENABLED` (default on; `0` removes `/v1/connect/ws` and `/connect/`), `JAM_CONNECT_ORIGIN` (the phone remote's https origin, e.g. `https://52.19.60.1`; unset: the request's own scheme and host), `JAM_CONNECT_MAX_GROUPS` (10000), `JAM_CONNECT_PAIR_BUCKET` (typed codes per IP, default `5,0.1`), `JAM_CONNECT_WEB_DIR` (where the remote's files are; default `web/connect`). Module: `src/connect/ConnectGateway.ts` (sockets, groups, pairing) and `src/connect/ConnectWeb.ts` (the remote). Single process only.

## Redis layout (Phase 11, doc §12.1)

Room keys carry the room id as a Cluster hash tag (`{id}`), so one room's keys share a slot. The room write's MULTI also touches `jam:join:{token}` and `jam:rooms`, which carry no tag, so it is not legal on Redis Cluster as it stands; the deployment uses Sentinel, where it is.

| Key | Type | Notes |
|---|---|---|
| `jam:{id}:meta` | hash | scalar fields as JSON plus `ver` (random per write); TTL (idle TTL + 1 h) refreshed on every mutation (11.2.1). Includes `denylist` and `admitted` (participant id + SHA-256 of the link each key joined with, M10-46; a record without it reads as empty) |
| `jam:{id}:queue` | sorted set | queue items, score = position (11.2.2) |
| `jam:{id}:participants` + `:pdata` + `:joined` | set + hash + hash | ids; records (with order); first-join server time per id, the failover order (11.2.3) |
| `jam:{id}:playhead` | string | last host pulse, **PX 2000** (11.2.4) |
| `jam:{id}:rx` | hash | reaction rollup, `minute|emoji` → count (HINCRBY) |
| `jam:{id}:lock` | string | room lease, PX 2000 (ADR-0091) |
| `jam:{id}:closed` | string | tombstone for an hour: never rebuild a room closed on purpose |
| `jam:join:{token}`, `jam:rooms` | string, sorted set | join-link index; rooms by last activity (sweeper) |
| `jam:timers`, `jam:orchestrators`, `jam:gateways`, `jam:gw:{id}:rooms` | sorted sets, set | shared grace timers, membership, a gateway's rooms (reaper) |
| `jam:flags`, `jam:summaries`, `jam:epoch` | hash, stream, string | kill switches, end-of-room summaries, data-loss detector |
| `jam:room:{id}`, `jam:orch:{instance}` | Pub/Sub channels | per-room fan-out (11.2.5); commands to the owner orchestrator |

Queue changes, host transfer and every other mutation are **write-then-broadcast** through the orchestrator's outbox (11.2.6, ADR-0090).

Grace timers in `jam:timers` are delivered at least once (ADR-0239): a due timer is claimed under a lease and removed only after its handler finished, and a Schedule or Cancel Redis didn't confirm is re-sent on every poll. **Clocks:** timer due times and gateway/orchestrator heartbeat expiry compare `Date.now()` from different processes. On one host (every deployment today) that is one clock; processes on separate machines need synchronised clocks (NTP), or a skew of a few seconds shifts the grace period and can reap live gateways (heartbeat TTL 10 s).

## Postgres (11.3)

```mermaid
erDiagram
    room_summary ||--o{ track_play : "session_id"
    room_summary ||--o{ reaction_rollup : "session_id"
    room_summary {
        text session_id PK
        timestamptz closed_at PK "partition key, monthly"
        timestamptz created_at
        text close_reason
        int peak_participants
        int distinct_participants
        int queue_adds
        int chat_messages
        int host_changes
        int failovers
        int tracks_played
        int reactions_total
    }
    track_play {
        text session_id PK
        timestamptz played_at PK "partition key, monthly"
        int position PK
        text video_id
    }
    reaction_rollup {
        text session_id PK
        timestamptz minute PK "partition key, monthly"
        text emoji PK
        int count
    }
```

Written once per room, when it expires, by `jam-persist` (ADR-0094). Each table has a DEFAULT partition; `jam.ensure_partitions()` creates last month to three months ahead (the migration and the worker call it), `jam.drop_partitions_before(n)` is the retention job (run by the owner). Roles: `jam_migrator` owns, `jam_writer` inserts, `jam_reader` reads. `npm run migrate` applies `db/migrations/*.sql` (checksummed, under an advisory lock).

## Tasks (from the plan)

- [x] 10.2.1 orchestrator / gateway / `Bus` (in-process)
- [x] 10.2.2 `StateStore` in-memory
- [x] 10.2.3 Single process runs both
- [x] 10.4.1–10.4.9 FR-01…FR-15 with integration tests (server side; the client half lands with 10.6/10.7)
- [x] 11.1 Split into deployables, Redis Bus (2026-11-27; ADR-0090, ADR-0091; the FR suite passes on 2 gateways + 2 orchestrators)
- [x] 11.2 Redis keys (table above)
- [x] 11.3 Postgres: schema of our own (doc §8 is not in the repo), monthly partitions, rollup reactions, persistence worker; own migration runner instead of node-pg-migrate (ADR-0094)
- [x] 11.4 Resilience: fail-fast writes + write-ahead buffer replayed in order, stale-but-served reads (≤3 s), reconstruction from a local copy or a roll call (ADR-0093)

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
| FR-14 | kick, no rejoin | `fr14-15`: denylist, rotation; M10-46: old link readmits only keys admitted with it, never a kicked key |
| FR-15 | GET /meta | `fr14-15` |

FR numbering follows the roadmap's grouping; the design doc with the original FR text is not in the repository.

## Open questions

- ~~Write-ahead buffer size and replay ordering~~: 20,000 rooms / 60 s for state (coalesced per room), 50,000 messages / 15 s for the Bus, both in order (ADR-0093).
- ~~Where the timers go~~: a claimable sorted set, not key-expiry notifications (those are fire-and-forget and lost while a subscriber is down) and not a leader (ADR-0091).
- Whether `/meta` should report load (rooms, sockets) once there is an operator view; today it reports nothing about rooms on purpose (operators have `/metrics`).
- Token buckets stay per orchestrator (soft state kept on one instance by rendezvous ownership). Revisit if abuse shows up across ownership changes.
- ~~TLS in our Redis client~~: node:tls with CA and name checks and client certificates, Redis and Sentinel TLS-only in the stacks (M11-26, ADR-0176).
