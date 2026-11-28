# Unrecorded Connect

> **When to read this:** changing anything about moving playback between the user's own devices: the `/v1/connect/ws` socket, `protocol/jam/schemas/connect_*.schema.json`, `server/jam/src/connect/`, the phone remote in `server/jam/web/connect/`, `engine/*/Connect/`, or the devices UI (`app/qml/connect/`).

**Status:** plan 10.10, implemented 2026-11-28 on branch `phase/10-connect` (ADR-0200 to ADR-0205, Engine API v18). Server, engine, desktop UI and phone remote are done and tested against a local server; the two-PC and phone checks wait on the user (`docs/NEEDS_YOU.md`). Not deployed yet (see [Deploying](#deploying)).

```mermaid
flowchart LR
    subgraph G["one listener's Connect group"]
        D1["Desk PC<br/>Unrecorded (plays)"]
        D2["Laptop<br/>Unrecorded"]
        P["Phone<br/>/connect/ remote (PWA)"]
    end
    S["Jam server<br/>(the same process and port)<br/>blind relay + pairing desk"]
    D1 <-- "sealed boxes<br/>(presence, commands, transfers)" --> S
    D2 <-- "sealed boxes" --> S
    P <-- "sealed boxes" --> S
    YT1["YouTube Music<br/>(Desk's own session)"] --- D1
    YT2["YouTube Music<br/>(Laptop's own session)"] --- D2
```

Connect is Spotify Connect for the user's own devices: see every running Unrecorded and the phone in one list, move what's playing to another device without a gap, and control whichever device plays from any other. It reuses the Jam server (one deployment), its envelope and schema tooling, the per-install Ed25519 key (ADR-0063) and server identity proof (ADR-0190), and the Jam client's clock sync. **Each device plays with its own YouTube Music session.** Only video ids and public track metadata travel between devices, sealed so the server can't read them.

## What the server learns

| The server sees | It never sees |
|---|---|
| a group id (a hash of a token derived from the group secret) | the group secret, or the token beyond hashing it |
| each device's public key and IP, when it is online | device names, types, what plays, positions, volumes, queues |
| that device X sent a box of N bytes to device Y or to all | anything inside a box |
| that a pairing code was shown and redeemed (it issues them) | the pairing key, the check code, the new device's name |

Nothing is written to disk on the server: a group exists in memory while a device is in it, and its denylist (removed devices) is remembered for 30 days after it empties. Groups are per server, so all devices of a group use the server the group was made on (stored with the secret).

## Keys and boxes (ADR-0201)

- **Group secret G**: 32 random bytes, made by the first device. Travels only inside a pairing box. Stored per device: desktop `<Data>/connect-group.bin` (DPAPI, like `jam-key.bin`), phone IndexedDB (as non-extractable WebCrypto keys; the raw secret isn't kept).
- **Group token** `T = HKDF-SHA256(G, salt "", "unrecorded-connect-v1 token")`, sent in `hello`; the server keeps `group_id = b64url(SHA-256("unrecorded-connect-gid\n" + T)[0..16])`.
- **Box key** `K = HKDF-SHA256(G, salt "", "unrecorded-connect-v1 box")`, AES-256-GCM with a random 12-byte nonce and AAD `unrecorded-connect-box-v1\n{group_id}\n{from}\n{to or *}`. `from` is stamped by the server from the verified key, so a box can't be replayed as from someone else, to someone else, or as a broadcast.
- **Device id** `b64url(SHA-256("connect-did\n" + group_id + "\n" + public_key)[0..16])`, computed by the server and derivable on devices.
- **Inside a box**: an Envelope `{v, boot, n, t, kind, body}` (`connect_e2e.schema.json`). Receivers validate it like a server frame, then drop it if `n` doesn't grow within that sender's `boot`, if `boot` is one the sender already moved on from, or if `t` is more than 60 s off their server clock. A receiver keeps a sender's counters until it has heard nothing from it for 3 minutes, **never dropping them because the server says the device went offline** (the server is who the guard is for, ADR-0230).

The engine's `ConnectCrypto` and the phone's `connect-crypto.js` are twins. `tests/engine/Connect/ConnectTests.cpp` checks the C++ side against vectors made with the JS module, and the server tests use the JS module itself, so all three agree.

## Pairing (ADR-0202)

```mermaid
sequenceDiagram
    autonumber
    participant A as Desk (in the group)
    participant S as Server
    participant B as New device
    A->>S: pair_start
    S-->>A: pair_code (ABCD-1234, 2 min)
    Note over A: shows the code and a QR of<br/>https://server/connect/#pair=ABCD1234
    B->>S: pair_hello {code, commitment = H(keyB, nonce)}
    Note over S: per-IP and server-wide limits first,<br/>then the code is burned (single use)
    S-->>B: pair_waiting
    S-->>A: pair_request {commitment}
    A->>S: pair_key {keyA (ephemeral X25519)}
    S-->>B: pair_key {keyA}
    B->>S: pair_reveal {keyB, nonce, sealed name/type}
    S-->>A: pair_reveal
    Note over A: checks H(keyB, nonce) == commitment,<br/>derives the pairing key and 6-digit check code
    Note over A,B: both screens show "042 917": the user compares
    A->>S: pair_grant {G sealed with the pairing key}
    S-->>B: pair_granted, then closes the pairing socket
    B->>S: new socket: hello with T(G)
```

- **Codes**: 8 characters of Crockford base32 (40 bits), single use (burned on the first redeem, right or wrong outcome), valid 2 minutes, one per showing device, at most 3 pairings per group at once. The server stores only their SHA-256.
- **Brute force**: typed codes are limited per IP (5 burst, 1 per 10 s) and server-wide (60 burst, 2 per s) before the code is looked at. With at most 3 live codes per group and a 2-minute life, a guesser from one IP gets about 17 tries per code life: odds around 1 in 10^10 per live code.
- **The check code** stops whoever relays the exchange (the server, or someone who got the code) from sitting in the middle: the new device commits to its key before it sees the inviter's, so a man in the middle gets one guess at making both screens show the same 6 digits (1 in 10^6), and a failed guess burns the code. The user approves on the device that is already in the group, never on the new one.
- **QR code**: `https://<server>/connect/#pair=<code>`. The fragment never leaves the phone (browsers don't send it); the remote reads it once and erases it from the address bar and history. Engine `QrCode` is our own encoder (byte mode, level M, versions 1 to 10).
- **Joining by code on the desktop** tries each configured server in turn (the code lives on the inviter's server); a 4004 moves to the next. Joining leaves the previous group only once the grant arrives.

## Presence and authority (ADR-0203)

```mermaid
stateDiagram-v2
    [*] --> Idle: online
    Idle --> Active: local playback starts<br/>(claim epoch = max seen + 1)
    Idle --> Active: transfer_commit / play_here
    Active --> Idle: a higher (epoch, id) claim appears<br/>(pause here)
    Active --> Idle: handoff: fade out at the switch
    Active --> Active: commands from any device
```

- Each device broadcasts `presence` every 5 s and on change (at most 4 per second): name, type, can-play, active + epoch, state, now playing, position with its server time, duration, volume, mute, shuffle, repeat, queue length. A device silent for 15 s is dropped; the server's `device_offline` drops it at once.
- **The device that plays is the authority**: the highest `(epoch, device id)` among devices claiming `active` that can play. Pressing play on a device claims `max epoch + 1`, so the newest action wins and two devices never keep playing together: the one that sees a higher claim pauses.
- Commands (`play`, `pause`, `toggle`, `seek`, `next`, `previous`, `volume`, `mute`, `shuffle`, `repeat`, `queue_add`, `queue_next`, `queue_remove`, `queue_move`, `queue_jump`) go to the authority, which runs them on its own player and answers `command_result` (`not_active` if it isn't the authority). `play_here` (with tracks) asks any device to start playing them, which makes it the authority. The queue is fetched with `queue_request` → `queue_state` (from the current item, at most 100 entries; item ids are the playing device's own).
- **A device that starts while another plays** (ADR-0205) shows that device's track and live position ("Playing on Desk") instead of its own restored song: the engine is told through `IConnectPlayer::OnRemoteAuthority(true)` and drops a restored resume cue so nothing local starts by accident; the app's player bar switches to the remote device and its buttons control it.

## Transfer (ADR-0204)

```mermaid
sequenceDiagram
    autonumber
    participant R as Any device
    participant S as Sender (plays)
    participant T as Target
    R->>S: transfer_request {to: T}
    S->>T: transfer_offer {current + 99 upcoming, pos, playing, shuffle, repeat, context, epoch+1}
    Note over T: loads items[0] PAUSED at about pos:<br/>its own session resolves and buffers the stream
    T->>S: transfer_ready {lead_ms}
    Note over S: start = now + max(lead, 300) + RTT<br/>pos = where S will be at start
    S->>T: transfer_commit {start_at_server_ms, pos_ms, epoch}
    Note over T: seeks to pos (still paused)
    Note over S,T: at start (each on its own synced server clock)
    S-->>S: 400 ms equal-power fade out, then pause
    T-->>T: play (late? skip ahead by the lateness)
```

Both sides act on the same server time (each device runs `ClockSync` on pings to the server), so the target's first sample lands where the sender's audio is, and the fade overlaps instead of leaving silence. Measured in `ConnectE2E.TransferHandsOffWithoutSilenceAndRemoteControlWorks` on one PC: the target starts within a few ms of the sender's fade start (asserted under 120 ms; the M10 exit asks for under 1 s of silence). Timeouts: 12 s for the target to load (else `transfer_abort unavailable`), 6 s for the commit after ready. The target keeps its own volume (speakers differ); `volume` in the offer is informational.

## The socket

`GET /v1/connect/ws` on the Jam server's port (`server/jam/src/connect/ConnectGateway.ts`), Jam envelope (`seq` always 0). First frame: `challenge {nonce, connect: 1, server_time_ms}`; then optionally `server_auth` → `server_proof` (context `connect`, session `""`, ADR-0190), then `hello` (a member: group token, public key, Ed25519 signature over `unrecorded-connect-v1\nhello\n{nonce}\n{public_key}`) or `pair_hello` (a new device with a code).

| Close | Meaning |
|---|---|
| 1000 | left, or a pairing socket finished |
| 1009 | frame over 64 KiB |
| 4000 | no hello in time |
| 4001 | handshake failed (bad signature, version, rate limited pairing, capacity) |
| 4002 | binary frame |
| 4003 | this device was removed from the group |
| 4004 | no such pairing code |
| 4005 | replaced by a newer socket with the same key (another window) |
| 4006 | the group was retired (replaced after a removal) |
| 4007 | group full (10 devices online at once) |
| 4008 | frame flood |

Limits (`server/jam/src/config.ts`): 10 devices online per group, relay 60 burst / 20 per s per socket plus a byte budget of 1 MiB burst / 256 KiB per s counted once per recipient (a broadcast to 9 devices costs 9 times its size; over it: `error rate_limited` "too much data", ADR-0230), at most 32 removed ids remembered per group (oldest first out), frames as the Jam, `pair_start` 3 burst / 1 per 10 s, typed codes as above, 10,000 groups in memory, the Jam's per-IP connection cap.

## Removing a device

`remove_device` cuts it off now (close 4003) and denylists its key in this group. Then the remover makes a new group secret, sends it sealed to each other device online (`rekey`, answered `rekey_ack`), sends `retire` (the old group id is refused for 30 days, close 4006 for anyone still in it) and moves itself. A device that was offline during the removal finds its group retired and must be paired again; that is the price of the removed device keeping a copy of the old secret.

## The phone remote (10.10.6)

`https://<server>/connect/` (`server/jam/web/connect/`, served by `ConnectWeb.ts` from a fixed file list): pair by typing the code (or scanning the QR, which fills it in), then a device list, transport controls, seek, volume, "Play on", and the queue with play/remove. Playing *on* the phone needs a mobile client (later).

- Strict CSP (`default-src 'none'`, `script-src 'self'`, no inline script or style, images only from YouTube's image hosts, `connect-src 'self'`, `frame-ancestors 'none'`), `nosniff`, `no-referrer`, `X-Frame-Options: DENY`, GET and HEAD only.
- Every other device's text is rendered with `textContent`; boxes are opened, replay-checked and shape-checked before use.
- No cookies or ambient credentials exist on these paths (the group token travels inside `hello`, never in a URL), so cross-site requests can't act as the user; the Origin check (`JAM_CONNECT_ORIGIN`) is defence in depth against cross-site WebSocket hijacking.
- Needs WebCrypto Ed25519 and X25519 (Chrome 133+, Safari 17+, Firefox 130+).

## Engine and app

```mermaid
flowchart LR
    UI["ConnectBridge (QML Connect)<br/>devices button, Playing on bar,<br/>pairing dialogs"] -->|"Start, AddDevice, JoinWithCode,<br/>Approve/Decline, TransferTo,<br/>SendCommand, RemoveDevice, LeaveGroup"| CC["Engine::Connect()<br/>ConnectClient (own thread)"]
    CC -->|"ConnectChanged, ConnectNoticeRaised,<br/>ConnectVolumeRequested"| UI
    CC --> ECP["EngineConnectPlayer"] -->|"PrepareTransfer, SetFadeGain,<br/>Play/Pause/Seek/Next, queue edits"| PC["PlaybackController + QueueModel"]
    CC --> WS["IJamTransport (WinHTTP, no cookies)"]
```

- `engine/*/Connect/`: `ConnectCrypto` (keys, boxes, pairing math, replay guard), `ConnectPairing` (inviter and joiner state machines), `ConnectDevices` (presence table, timeouts, authority), `ConnectHandoff` (timing), `ConnectProtocol` (schemas via the embedded `connect_*` files), `ConnectGroupStore`, `ConnectClient` (thread, socket, everything above), `EngineConnectPlayer`, `SimulatedConnectPlayer`, `QrCode`. `Crypto/X25519` is our own (TweetNaCl structure, RFC 7748 vectors).
- Nothing is sent anywhere until the user makes a group ("Add a device") or joins one; `Start` connects only if `connect-group.bin` exists.
- `ytm-cli connect-client` is a headless device with the simulated player (see TESTING.md).

## Deploying

The server change is backward compatible: Engine API v15 to v17 clients never open `/v1/connect/ws`, and nothing about the Jam paths changed. The same image serves both.

1. Build the image from this branch (the Dockerfile now copies `server/jam/web/connect`).
2. `server/jam/deploy/aws/setup.sh` passes `JAM_CONNECT_ORIGIN=https://$JAM_PUBLIC_IP`; re-run it through SSM as for any update (JAM_OPERATIONS.md, "Updating the server").
3. Check `https://<ip>/connect/` loads with the CSP header, and `ytm-cli connect-client --server https://<ip> --pair` shows a code.

New configuration: `JAM_CONNECT_ENABLED` (default on; `0` turns the socket and the remote off), `JAM_CONNECT_ORIGIN` (the remote's https origin), `JAM_CONNECT_MAX_GROUPS` (10000), `JAM_CONNECT_PAIR_BUCKET` (typed codes per IP, `5,0.1`), `JAM_CONNECT_WEB_DIR` (tests). Connect runs in the single-process server only: the split topology routes by URL path and the Connect path carries no group id.

## Tests

- Server: `server/jam/test/connect/connect.test.ts` (16 tests, real sockets, the remote's own crypto) and `attacks.test.ts` (9 tests: the attacks of the 2026-11-28 own-code exploit review, raw frames where a client library wouldn't send them).
- Engine: `tests/engine/Connect/ConnectTests.cpp` (25 unit tests, including RFC 7748 iterated vectors, every low-order X25519 input and a timing check of the ladder), `ConnectIntegrationTests.cpp` (6 end-to-end tests against the real server, label `jam`).
- App: `tests/qml/tst_connect.qml`.
