# Jam protocol

> **When to read this:** changing anything in `protocol/jam` (the envelope, events, client commands or REST contracts), or the identity handshake.

**Status:** Planned (Phase 10)

## Join and late-join snapshot

```mermaid
sequenceDiagram
    autonumber
    participant G as Guest engine
    participant REST as Jam REST
    participant GW as Gateway
    participant OR as Orchestrator
    participant H as Host engine
    G->>REST: resolve join link, 128-bit token
    REST-->>G: session_id + WS endpoint
    G->>GW: WS connect, handshake signed with Ed25519 key
    GW->>OR: validate identity, denylist check
    OR-->>GW: accepted
    GW-->>G: state_snapshot within 1s, FR-11
    GW-->>G: last 50 chat messages
    GW-->>H: participant_joined
    loop every 1s
        H->>GW: playhead pos_ms
        GW-->>G: playhead, seq n
    end
    G->>G: seq gap detected
    G->>GW: request snapshot resync
```

## Host failover

```mermaid
sequenceDiagram
    autonumber
    participant H as Host
    participant GW as Gateway
    participant OR as Orchestrator
    participant E as Earliest joiner
    participant O as Other guests
    H-xGW: connection lost
    GW->>OR: host disconnected
    Note over OR: 5s grace period, FR-09
    OR->>OR: pick earliest joiner
    OR-->>GW: host_changed
    GW-->>E: host_changed, "You're the DJ now"
    GW-->>O: host_changed
    E->>GW: playhead pulses resume
```

## Envelope

Every message is `{type, seq, ts, payload}`. `seq` is per room and assigned by the gateway; clients use gaps to trigger a snapshot resync.

| Server → client event | Purpose |
|---|---|
| `state_delta` | incremental room state change |
| `state_snapshot` | full state for late joiners and resyncs |
| `playhead` | host pulse with `pos_ms` |
| `reaction_burst` | aggregated reactions |
| `chat_message` | chat |
| `host_changed` | failover or transfer |
| `participant_joined` / `participant_left` | presence |
| `error` | typed error |

Client → server commands are defined alongside these in doc §9.

**REST contracts:** CreateRoom, AddToQueue, Skip, TransferHost, Meta (`GET /meta`, FR-15).

## Identity and security

- Per-install **Ed25519 keypair**, plus the YTM display name, avatar and channelId. The handshake is signed.
- `host_token` proves host authority.
- **Join links are 128-bit random tokens, separate from `session_id`.**
- Room denylist (FR-14): kicked participants can't rejoin.
- Token buckets: reactions **10 burst / 3 per second**, chat **5 burst / 1 per second** (doc §13).
- ADR: there is no "YTM Auth Service", so identity is self-asserted plus key continuity.

## Schemas and codegen

- JSON Schemas in `protocol/jam/` for the envelope, every event, the commands and REST bodies.
- TypeScript types are generated for the server; C++ validates with valijson.

## Tasks (from the plan)

- [ ] 10.1.1 Schemas for envelope, events and commands
- [ ] 10.1.2 REST contracts
- [ ] 10.1.3 TS type generation, valijson validation in C++
- [ ] 10.3 Identity and security (keypair, `host_token`, join tokens, denylist, rate limits, ADR)

## Open questions / to fill in during implementation

- Exact payload fields of each event (copy from doc §9 as schemas land).
- Handshake challenge format (what is signed, nonce, replay window).
- Schema versioning and how old clients are rejected.
- `ts` units and clock (server time in ms?).
