# Jam client sync

> **When to read this:** working on the engine's `JamClient`, clock sync, the DriftController, the track-transition handshake, or the drift-meter.

**Status:** Planned (Phase 10)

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

Repeated ping/pong samples. Take the **minimum-RTT** sample and compute `offset = server_ts − (local_ts − RTT/2)`. Refresh periodically.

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

- [ ] 10.5 Clock sync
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

- Number of ping/pong samples per refresh, and the refresh interval.
- Hysteresis around the 50ms and 300ms thresholds to avoid flapping.
- How drift is smoothed across pulses (single sample vs. moving window).
- Whether the hard-seek target adds the expected seek latency.
