# Jam client sync

> **When to read this:** working on the engine's `JamClient`, clock sync, the DriftController, the track-transition handshake, or the drift-meter.

**Status:** implemented (10.5 client side, 10.6, 10.8.1 and 10.8.3; 2026-11-26, `phase/10-jam-client`).
- **Code:** `engine/Public/Jam/`, `engine/Private/Jam/`, and the WinHTTP transport in `engine/Private/Platform/Win/WinHttpJamTransport.cpp`.
- **Still open:** `tools/drift-meter` (10.8.2) is built, but measuring real audio drift needs a run on two signed-in instances (procedure below).
- **See also:** wire format in [JAM_PROTOCOL.md](JAM_PROTOCOL.md); decisions in ADR-0071 to ADR-0076.

![Animated Jam sync pulse: the host sends pos_ms every second through the Jam server to three guests, each correcting drift differently](../diagrams/jam-sync-pulse.svg)

The host sends a `pos_ms` pulse every second, read from its **audio sample clock**. The server fans it out. Each guest converts it to local time with its clock offset and compares it with its own playhead. Guest A is inside 50ms and does nothing, Guest B nudges its playback rate by up to 2% until it converges, and Guest C is more than 300ms out and hard-seeks.

## How the client is built

```mermaid
flowchart LR
    subgraph JT["Jam thread (JamClient::Run)"]
        Q["command queue<br/>(UI calls return at once)"]
        P["JamProtocol<br/>size + depth caps, valijson<br/>on the embedded schemas"]
        SQ["SeqTracker<br/>gap → resync"]
        CS["ClockSync<br/>min-RTT of 16, slew"]
        R["JamRoom<br/>room copy"]
        F["JamFollower ~10 Hz<br/>+ exact wake-ups"]
        D["DriftController<br/>median-5, 50/20/300 ms, ±2%"]
    end
    RD["reader thread<br/>(blocks in Receive)"] -- "frames" --> P
    WS["IJamTransport<br/>WinHTTP WebSocket + REST"] --- RD
    P --> SQ --> R
    P --> CS
    R --> F
    CS --> F
    F --> D
    F -- "Load / Play / Pause /<br/>Seek / SetRate" --> PL["IJamPlayer<br/>EngineJamPlayer → PlaybackController<br/>(SimulatedJamPlayer in tests and ytm-cli)"]
    F -- "host: 1 Hz playhead,<br/>skip one lead before the end" --> WS
    K["JamIdentity<br/>Ed25519, jam-key.bin (DPAPI)"] -. "signs hello" .-> WS
    JT -- "JamChanged, JamChat,<br/>JamReactions, JamNoticeRaised" --> UI["EventBus → JamBridge (QML)"]
```

```mermaid
stateDiagram-v2
    [*] --> Idle
    Idle --> Connecting: Create (POST /v1/rooms) or Join (GET /v1/join)
    Connecting --> Connected: challenge → signed hello → welcome + snapshot
    Connected --> Reconnecting: socket closed, error, or 12 s silent
    Reconnecting --> Connected: backoff 0.5 s doubling to 15 s ±30%, hello, fresh snapshot
    Reconnecting --> Ended: 30 failed tries
    Connected --> Ended: Leave, 4003 kicked, 4004 closed, 4005 replaced, 4001 refused
    Ended --> Connecting: Create or Join again
```

| Piece | File | What it does |
|---|---|---|
| `JamClient` | `Jam/JamClient.h` | Owns the Jam thread and one connection; public calls queue work and return at once. Handles: <br/>- REST create and join<br/>- the handshake and pings<br/>- seq tracking and the room copy<br/>- follower ticks and the host pulse<br/>- reconnects |
| `JamProtocol` | `Jam/JamProtocol.h` | Embeds the schemas from `protocol/jam/schemas` at build time (`generated/JamSchemas.h`) and compiles each message type once with valijson. `$ref`s resolve only from the embedded set. <br/>- **Inbound:** 1 MiB cap, depth 16, envelope, then a fixed event table (unknown types are dropped and logged by name), then the payload.<br/>- **Outbound:** every command is validated before it is sent. |
| `JamIdentity` | `Jam/JamIdentity.h` | The install key (ADR-0071), base64url, and `HelloSigningInput`, which builds `unrecorded-jam-v1\nhello\n{session_id}\n{nonce}\n{public_key}` |
| `SeqTracker` | `Jam/SeqTracker.h` | ADR-0066's seq rule. Drops state broadcasts while a resync is pending |
| `ClockSync` | `Jam/ClockSync.h` | See "Clock sync" |
| `JamFollower`, `DriftController` | `Jam/JamFollower.h`, `Jam/DriftController.h` | See "DriftController" and "Track transition" |
| `EngineJamPlayer` | `Jam/EngineJamPlayer.h` | Local playback driven by the room (ADR-0073) |
| `SimulatedJamPlayer` | `Jam/SimulatedJamPlayer.h` | A silent player with a virtual sample clock, clock skew in ppm, load and seek latency, and region-blocked ids |
| `JamLink` | `Jam/JamLink.h` | Server URL rules (https/wss; http/ws only for loopback), share links, and the `ws_path` check |

## Verifying the server (ADR-0190)

```mermaid
stateDiagram-v2
    [*] --> Preflight: Create / Join (pinned server)
    [*] --> Rest: unpinned (custom, no key)
    Preflight --> Rest: POST /v1/server-auth verified
    Preflight --> NextServer: CryptoError (wrong key, 404, bad cert)
    NextServer --> Preflight: another server in the plan
    NextServer --> Ended: none left: "Couldn't verify the Jam server..."
    Rest --> Handshake: CreateRoom / ResolveJoin (cert re-checked)
    Handshake --> AwaitProof: challenge, pinned: send server_auth
    Handshake --> AwaitWelcome: challenge, unpinned: hello
    AwaitProof --> AwaitWelcome: server_proof verified: hello
    AwaitProof --> Ended: bad proof, or closed 4001 instead
    AwaitWelcome --> Live: welcome
```

`JamServerTarget` carries each server's `JamServerTrust` (pinned keys, expected server id, whether the proof must be bound to the TLS certificate). `JamClient::AuthenticateRest` runs the REST pre-flight; the socket path adds the `AwaitProof` phase before hello, and every reconnect proves the key again. Frames other than `challenge`, `server_proof` and `error` are ignored before hello, and `welcome` counts only after our hello. `JamServerAuth` (pure functions) builds the signed input, verifies proofs, makes nonces (`BCryptGenRandom` through `AesGcm::RandomBytes`) and fingerprints. The WinHTTP transport reports the SHA-256 of the leaf certificate it was served (`WINHTTP_OPTION_SERVER_CERT_CONTEXT`, read on the request handle before the WebSocket upgrade), which is what the proof is bound to. A TLS-inspecting proxy or antivirus that re-signs traffic therefore makes built-in servers fail verification: that is a man in the middle, and refusing it is the point.

The snapshot carries `ServerLabel`, `ServerTrust` (`Unverified`, `Verifying`, `Verified`), `ServerKeyFingerprint` and `bServerChannelBound`; the Jam page shows them in the server line ("Server: Europe (Ireland)", Verified with the key fingerprint as a tooltip, or "Unverified server" for a custom server without `jam.server_key`). `ytm-cli jam-client` prints `server-trust ...` and takes `--server-key <key>` (repeatable) to pin a custom server or to replace the built-in pins, so a wrong key can be shown to be refused.

## Choosing the server (ADR-0186)

```mermaid
flowchart TD
    S["jam.server"] -->|auto, default| A["probe GET /meta x2 on eu-1 and us-1<br/>(once per run, 3 s timeout each)"]
    S -->|eu-1 / us-1| B["that server first"]
    S -->|custom| C["jam.server_url only"]
    A --> O["order: answering servers by RTT,<br/>silent ones last"]
    O --> CR{"Create"}
    B --> CR
    CR -->|"first that answers 201"| ROOM["room on that server"]
    O --> JN{"Join token"}
    B -->|"then the other built-in"| JN
    JN -->|"404: next server"| JN
    JN -->|"200"| ROOM2["joined there"]
    C --> CR & JN
```

The two production servers ship in the app (`engine/*/Jam/JamServers`; JAM_OPERATIONS.md, "Production: AWS"). `JamBridge` turns the settings into a `JamServerPlan` and hands it to `JamClient::Create` / `Join`, which order it on the Jam thread (`OrderServers`) and walk it. Share links carry no server, which is why a join asks every built-in server; with a custom server, the token goes to that server only. `JamClientSnapshot::ServerUrl` names the server actually used, and `ytm-cli jam-client --server auto|eu-1|us-1|<url>` drives the same plans. Settings, Jam server: Auto (lowest latency), Europe (Ireland), US East (Virginia), or Custom server (the URL field appears). Installs that already had a URL keep it (no `jam.server` yet means custom).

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

With the **fallback backend** there is no rate control, so the client runs in hard-seek-only mode and the UI flags it ("Basic sync (backup player)"). The fallback publishes its position about once a second, so it is extrapolated between updates.

**As built (ADR-0074):**
- **Measurement:** `drift = local sample-clock position − expected`. For guests, expected is the host's last pulse moved forward to now, `pos_ms + (server_now − sampled_at_server_ms)`. The pulse is used only while it is fresh (under 3 s), from the current playback epoch, and says playing; otherwise expected comes from the room schedule.
- **Smoothing:** thresholds see the median of the last 5 measurements (10 Hz), so one late pulse can't trigger a seek. A hard seek needs two samples that agree: the whole middle pair of the window must be over 300 ms on the same side. With two samples that means both of them; the median of an even count is the mean of the middle pair, and one stale pulse used to pull that mean over the limit on its own (0 and 700 ms average 350; ADR-0235).
- **Hysteresis:** correction starts above 50 ms and stops under 20 ms.
- **Rate:** `1 − drift / 1.5 s`, clamped to ±2%. At the cap a guest gains or loses 20 ms per second, so 50 ms closes in about 2.5 s and 100 ms in about 5 s. A 300 ms drift would take 15 s, which is why anything over 300 ms seeks instead.
- **Seeks:** aim at the expected position plus a learned seek lead. Measurements are ignored for 1.2 s while the seek settles. After that, the first measurement moves the lead by half the residual (kept between 0 and 1000 ms).
- **The host doesn't correct itself:** it is the clock. Its pulse is read from its own sample clock and stamped with `server_now()` at the moment of the read.

## Clock sync

**Client side: done (10.6, `ClockSync`).** It follows the algorithm below:
- 8 pings 100 ms apart after `welcome`, then 4 every 30 s.
- A window of the last 16 samples; the minimum-RTT sample wins.
- Samples with an RTT over 1 s are dropped.
- Offset moves over 20 ms slew at 1 ms per 100 ms.
- Pongs are matched to the stored `t0` by `ping_id`.

Liveness uses the same pings. A keep-alive ping goes out after 4 s without any received frame; a host never hears its own pulses, so its own sends don't count. After 12 s of silence the socket counts as dead.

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

**As built (10.6.5):**
- **The host's early skip:** the host sends `playback skip` with `from_item_id` once its track is within `transition_lead_ms` + 100 ms of the end, so the next item's scheduled start lands where this one ends. With an empty queue it waits for the real end, and the room then stops.
- **Pre-resolve:** the local queue holds the room's next two items, and the PlaybackController's prefetcher downloads the next stream whole into the encrypted cache. At the transition, the load is a cache open.
- **Parked load:** listeners keep playing the old item and load the new one only 400 ms before `at_server_ms`, paused at `pos_ms`, so the old track isn't cut. The follower then wakes up at exactly `at_server_ms − offset` and starts output.
- **Late joiners and resumes:** seek to the expected position plus the learned seek lead, then play.

**Regional licensing (10.6.6):** a load that fails with `Unplayable` or `RegionRestricted` marks that room item as unavailable here. Nothing plays locally, the UI shows "Unavailable in your region", and the follower keeps following the room, so the next item loads and starts on schedule. There is no retry storm: other load errors retry at most 3 times, 8 s apart.

## Resilience

- **Reconnect:** WebSocket reconnect with exponential backoff: 0.5 s doubling to 15 s, ±30% jitter, 30 tries. The reconnect hello brings a fresh `state_snapshot`, which is the resync. A seq gap sends `resync`, and state broadcasts are dropped until its snapshot arrives. A `resync` answered with an error goes again after `retry_after_ms`; after three refusals in a row the client reconnects (ADR-0239).
- **Server errors (ADR-0239):** after `error internal` a command that ends the same when applied twice is sent again, at most twice (JAM_PROTOCOL.md, "Retries"); `queue_add` and `chat` qualify through their `cmd_id`. Anything else becomes a "may not have gone through" notice.
- **10 s open loop:** while disconnected, the follower keeps playing on the local clock against the last room state (`open-loop`). After 10 s it holds: the rate goes back to 1.0 and there are no corrections (`resyncing`, the UI's "Resyncing" pill) until the snapshot.
- **2 s jitter buffer:** the Player's ring buffer is already 2 s (`PlayerOptions::BufferLength`, 4.8), which is the Jam pre-roll. Jam mode needs nothing extra.
- **Terminal closes:**
  - **4003:** the host removed you.
  - **4004:** the room closed, or the link is no longer valid.
  - **4005:** another window on this PC took over with the same key.
  - **4001:** the server refused to let you in.
- **Rate limits:** a `rate_limited` error (with `retry_after_ms`) and the client's own buckets (chat 5 burst / 1 per s, reactions 10 burst / 3 per s) both become "Slow down a little" notices.
- **Flood close:** 4008 reconnects.
- **Host failover:** the earliest joiner gets `host_granted` ("You're the DJ now") and starts pulsing; everyone else follows the new pulse.

## Verification (10.8)

### 10.8.1 `ytm-cli jam-client`

```powershell
cd server\jam; npm ci; $env:JAM_PORT='8787'; node src/main.ts          # a local server
ytm-cli jam-client --server ws://127.0.0.1:8787 --create Friday --name Host --add dQw4w9WgXcQ:200:Song --crash-after 30
ytm-cli jam-client --server ws://127.0.0.1:8787 --join unrecorded://jam/<token> --name Guest1 --skew-ppm 2000 --seconds 60
```

- **Participants:** each one has a silent simulated player and an in-memory key.
- **Output:** a `link …` line, chat and reaction lines, and one status line per second (`conn`, `role`, `item`, `pos`, `sync`, `drift`, `rate`, `rtt`).
- **`--crash-after`:** exits without leaving, as a killed process would.
- **`--unavailable <id>`:** makes that track region-blocked for this participant.

### 10.8.2 `tools/drift-meter` (real audio)

```mermaid
sequenceDiagram
    participant A as App instance A (host)
    participant B as App instance B (guest, own YTM_DESKTOP_HOME)
    participant M as drift-meter
    A->>A: plays through WASAPI
    B->>B: plays through WASAPI
    M->>A: process-loopback capture (pid A)
    M->>B: process-loopback capture (pid B)
    M->>M: one QPC time base, 8 kHz mono, 2 s windows every 1 s,<br/>FFT cross-correlation ±1 s, parabolic peak
    M-->>M: per-window lag and confidence; p50 / p95 / max; mean (offset) vs jitter
```

The tool and its synthetic-signal tests live in `tools/drift-meter` (`ctest` runs the `DriftMeter*` tests). A positive lag means A plays later than B.

**Procedure for a real measurement.** It needs two signed-in sessions; the user's own account in both is fine for a short test.
1. Start the server locally (above) and set **Settings → Jam server** to **Custom server** with `ws://127.0.0.1:8787` in both instances (or leave it on Auto to use the production servers).
2. Start instance A normally.
3. Start instance B with its own data folder, so the single-instance rule lets it run: `$env:YTM_DESKTOP_HOME='C:\temp\ytm-b'; .\ytm-desktop.exe`. Sign in to B; it is a second profile, and A's session isn't copied.
4. In A: Jam → Start, add two or three songs, and copy the link.
5. In B: Jam → paste the link → Join.
6. While both play, run `drift-meter capture --pid-a <A pid> --pid-b <B pid> --seconds 120 --json drift.json`.
7. Repeat with B on a different output device, then under CPU load.
8. Record p50 and p95 of |lag| in the table below. The target is p95 under 300 ms; aim for under 50 ms.

Reading the output:
- **Mean:** the constant offset, from output-latency differences between devices.
- **Jitter:** p95 of |lag − mean|.
- **`low-peak` windows:** expected while a guest is in the middle of a rate correction, because the lag moves inside the window. `--window-ms 500` helps there.

### 10.8.3 Chaos-lite

These scenarios are in `ytm_jam_integration_tests` (`ctest --preset win-debug-jam`):
- **Host crash:** the host vanishes without leaving. With a 1.5 s grace, the earliest guest became host about 1.51 s later. Everyone kept playing and stayed together under the new host's pulse, and the new host could pause the room.
- **Network drop at a transition:** the guest's socket drops for 2 s just before the track change. The guest goes open loop and shows Resyncing, then reconnects. The snapshot carries the new track, and the guest ends up within 80 ms of the host.
- **Server freeze:** all server threads are suspended for 2 s. The guests keep playing, and nobody is declared dead.

A real process kill also ran live, with three `ytm-cli jam-client` processes:
- The host process exited without leaving.
- After the 5 s grace, the earliest guest got "You're the DJ now", and the other guest rate-corrected onto the new pulse.
- The run found the host keep-alive bug. It is fixed, with the regression test `HostStaysConnectedWhileOnlySendingPulses`.

## Tasks (from the plan)

- [x] 10.5 Clock sync, server side (ping/pong with protocol, wall and monotonic server time; client algorithm above)
- [x] 10.5 Clock sync, client side (with 10.6.1)
- [x] 10.6.1 Connection, reconnect, seq-gap resync
- [x] 10.6.2 Host pulse from the sample clock
- [x] 10.6.3 DriftController
- [x] 10.6.4 Open-loop and jitter buffer
- [x] 10.6.5 Track transition handshake
- [x] 10.6.6 Regional licensing handling
- [x] 10.6.7 Fallback hard-seek-only mode
- [x] 10.7 Jam UI: start/join, share link, participants and host badge, "added by", reactions, chat drawer, "Resyncing" pill, kick, transfer host (QT_UI.md)
- [x] 10.8.1 `ytm-cli jam-client` headless participants
- [ ] 10.8.2 `tools/drift-meter`: loopback capture from two instances, cross-correlation. **The tool and its synthetic tests are done; the measurement on two real signed-in instances is still to run** (procedure above). Target **p95 under 300ms**, aim for under 50ms
- [x] 10.8.3 Chaos-lite: kill the host, drop the network for 2s at a transition

**Exit M10:** 3+ clients on different machines stay audibly in sync, every FR test passes, failover completes in under 2s.

## Drift measurements

| Date | Clients | p50 drift | p95 drift | Notes |
|---|---|---|---|---|
| 2026-11-26 | 3 simulated players in one process, ±3000 ppm skew | n/a | worst 16 ms (20 samples after a transition) | `ThreeClientsPlayInSyncThroughATransition`. Spread between players read on one clock. Not real audio |
| 2026-11-26 | 3 `ytm-cli jam-client` processes, ±2000 ppm | smoothed drift 13 to 42 ms | n/a | Live on a local server, host killed at 30 s. Status lines, not audio |
| | 2 app instances, real audio | | | **To do:** the drift-meter procedure above |

## Open questions / to fill in during implementation

- **Ping samples and refresh interval:** implemented as proposed (8 on connect, 4 every 30 s, a window of 16). Confirm with drift-meter numbers.
- **Hysteresis:** answered. Correction starts at 50 ms and stops at 20 ms; a hard seek needs two samples over 300 ms (the whole middle pair of the window, ADR-0235).
- **Smoothing:** answered. The median of 5 measurements at 10 Hz.
- **Seek target:** answered. The expected position plus an adaptive seek lead.
- **Still open:** should the host correct towards the server schedule when its own playback stalls? Today the room follows the host (ADR-0074).
- **Still open:** at ±2%, a 300 ms drift takes 15 s to correct. If the drift-meter shows guests often parked in that band, consider seeking above 150 ms.
