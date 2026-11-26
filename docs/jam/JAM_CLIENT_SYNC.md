# Jam client sync

> **When to read this:** working on the engine's `JamClient`, clock sync, the DriftController, the track-transition handshake, or the drift-meter.

**Status:** server side of clock sync done (10.5, 2026-11-26); the client (10.6) is planned. Wire format: [JAM_PROTOCOL.md](JAM_PROTOCOL.md).

![Animated Jam sync pulse: the host sends pos_ms every second through the Jam server to three guests, each correcting drift differently](../diagrams/jam-sync-pulse.svg)

The host sends a `pos_ms` pulse every second, read from its **audio sample clock**. The server fans it out. Each guest converts it to local time with its clock offset and compares it with its own playhead. Guest A is inside 50ms and does nothing, Guest B nudges its playback rate by up to 2% until it converges, and Guest C is more than 300ms out and hard-seeks.

## DriftController

```mermaid
stateDiagram-v2
    [*] --> InSync
    InSync --> Correcting: drift 50 to 300ms
    InSync --> HardSeek: drift over 300ms
    Correcting --> InSync: drift under 50ms, rate back to 1.0
    Correcting --> HardSeek: drift over 300ms
    HardSeek --> InSync: seek done
    InSync --> OpenLoop: disconnected
    Correcting --> OpenLoop: disconnected
    OpenLoop --> InSync: reconnected within 10s
    OpenLoop --> Resync: still down after 10s
    Resync --> InSync: snapshot applied
    note right of Correcting
        RateController ±2%,
        converges over 1 to 2s
    end note
```

| Drift | Action |
|---|---|
| under 50ms | do nothing |
| 50–300ms | RateController ±2%, converging over 1–2s |
| over 300ms | hard seek |

With the **fallback backend** there is no rate control, so the client runs in hard-seek-only mode and the UI flags it.

## Clock sync

**Server side: done (10.5, 2026-11-26).** The gateway answers `ping` itself (no Bus hop, so the RTT reflects the network, not the orchestrator) with `pong {ping_id, client_ts, server_time_ms, server_wall_ms, server_mono_ms}`. `server_time_ms` is the protocol clock: epoch milliseconds from a monotonic source, anchored once at server start, so it never steps (ADR-0066). The other two are the raw wall and monotonic clocks, for diagnostics only. Pings are limited to 20 burst / 10 per second per socket. **Client side: to do in 10.6.**

```mermaid
sequenceDiagram
    autonumber
    participant C as JamClient
    participant GW as Gateway
    loop 8 samples, about 100 ms apart
        C->>C: t0 = local monotonic ms
        C->>GW: ping {ping_id, client_ts: t0}
        GW-->>C: pong {ping_id, client_ts: t0, server_time_ms: S}
        C->>C: t1 = local monotonic ms, RTT = t1 − t0
        C->>C: sample offset = S − (t1 − RTT/2)
    end
    C->>C: offset = the sample with the smallest RTT
    Note over C: server_now() = local_monotonic() + offset
    loop every 30 s while connected
        C->>GW: 4 more pings
        C->>C: keep the last 16 samples, re-pick the minimum RTT
    end
```

**Client algorithm (minimum-RTT sample, NTP-style):**

1. Use the engine's **monotonic** clock for `t0`/`t1` (`std::chrono::steady_clock`), never the wall clock, and put `t0` in `client_ts` so a pong can be matched even if `ping_id` wrapped.
2. For each pong: `RTT = t1 − t0`; `offset = server_time_ms − (t1 − RTT/2)`, which is the roadmap's `offset = server_ts − (local_ts − RTT/2)` with `local_ts` the receive time. The error of one sample is at most RTT/2, and it is smallest when the network was symmetric and quiet, which is why the **minimum-RTT** sample wins.
3. On connect: 8 pings about 100 ms apart (well under the 20-burst limit); take the minimum-RTT offset. Drop samples with RTT over 1 s.
4. Refresh: 4 pings every 30 s; keep a window of the last 16 samples and re-pick the minimum. If the newly picked offset moves by more than 20 ms, slew towards it (at most 1 ms per 100 ms of playback) instead of jumping, so the DriftController doesn't see a fake step.
5. `server_now() = steady_now() + offset`. Every scheduled start (`playback.at_server_ms`) and every `playhead.sampled_at_server_ms` is converted with it.
6. The host stamps each pulse with `sampled_at_server_ms = server_now()` at the moment it reads the sample clock; guests compare `pos_ms + (server_now() − sampled_at_server_ms)` with their own position (DriftController below).

Covered by `server/jam/test/fr/fr06-08-fanout.test.ts` (pong fields, monotonic server time, an offset computed the client's way within 1 s on loopback, ping rate limit).

## Track transition

```mermaid
sequenceDiagram
    autonumber
    participant S as Server
    participant G as Guest engine
    participant SR as StreamResolver
    participant AU as Audio
    S-->>G: next track + next_track_start_at, lead at least 500ms
    G->>SR: pre-resolve next stream
    SR-->>AU: URL, pre-buffer
    AU->>AU: start exactly at next_track_start_at, local clock + offset
    alt UNPLAYABLE in this region
        G->>G: mute locally, show "Unavailable in your region"
        G->>G: keep following the playhead
    end
```

## Resilience

- WS reconnect with backoff; seq-gap detection → snapshot resync.
- **10s open-loop** on disconnect (keep playing on the local clock).
- **2s jitter buffer** (pre-roll) in Jam mode.

## Tasks (from the plan)

- [x] 10.5 Clock sync, server side (ping/pong with protocol, wall and monotonic server time; client algorithm above)
- [ ] 10.5 Clock sync, client side (with 10.6.1)
- [ ] 10.6.1 Connection, reconnect, seq-gap resync
- [ ] 10.6.2 Host pulse from the sample clock
- [ ] 10.6.3 DriftController
- [ ] 10.6.4 Open-loop and jitter buffer
- [ ] 10.6.5 Track transition handshake
- [ ] 10.6.6 Regional licensing handling
- [ ] 10.6.7 Fallback hard-seek-only mode
- [ ] 10.7 Jam UI: start/join, share link, participants and host badge, "added by", reactions, chat drawer, "Resyncing" pill, kick, transfer host
- [ ] 10.8.1 `ytm-cli jam-client` headless participants
- [ ] 10.8.2 `tools/drift-meter`: loopback capture from two instances, cross-correlation. Target **p95 under 300ms**, aim for under 50ms
- [ ] 10.8.3 Chaos-lite: kill the host, drop the network for 2s at a transition

**Exit M10:** 3+ clients on different machines stay audibly in sync, every FR test passes, failover completes in under 2s.

## Drift measurements

| Date | Clients | p50 drift | p95 drift | Notes |
|---|---|---|---|---|
| | | | | |

## Open questions / to fill in during implementation

- Number of ping/pong samples per refresh, and the refresh interval (proposed above: 8 on connect, 4 every 30 s, window of 16; confirm with drift-meter numbers).
- Hysteresis around the 50ms and 300ms thresholds to avoid flapping.
- How drift is smoothed across pulses (single sample vs. moving window).
- Whether the hard-seek target adds the expected seek latency.
