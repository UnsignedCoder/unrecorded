# Jam protocol

> **When to read this:** changing anything in `protocol/jam` (the envelope, events, client commands or REST contracts), the identity handshake, or writing a client (the engine's `JamClient`, 10.6).

**Status:** v1 implemented (Phase 10.1, 10.3, 2026-11-26). Schemas: `protocol/jam/schemas/`. Generated TypeScript: `protocol/jam/generated/jam-types.ts`. Example frames for client tests: `protocol/jam/examples/`. Server: [JAM_SERVER.md](JAM_SERVER.md).

```mermaid
flowchart LR
    subgraph C["client (engine JamClient)"]
        K["per-install Ed25519 key"]
    end
    C -- "REST: CreateRoom, ResolveJoin,<br/>AddToQueue, Skip, TransferHost, /meta" --> S["Jam server"]
    C <-- "WebSocket /v1/rooms/{session_id}/ws<br/>{type, seq, ts, payload}" --> S
    S -- "challenge (nonce)" --> C
    K -. "signs hello" .-> C
    SCH[("protocol/jam/schemas<br/>JSON Schema, closed subset")] -. "validates" .-> S
    SCH -. "valijson" .-> C
    SCH -. "gen-types.ts" .-> TS["jam-types.ts"]
```

## Server authentication (ADR-0190)

```mermaid
sequenceDiagram
    autonumber
    participant C as Client (pinned keys for this server)
    participant S as Jam server (identity key on its own disk)
    Note over C,S: TLS first (Let's Encrypt IP certificate). The client hashes the leaf it was served.
    C->>S: POST /v1/server-auth {nonce: 32 fresh random bytes}
    S-->>C: {server_id, public_key, tls_cert_sha256[], signature}
    C->>C: key pinned? id matches? Ed25519 over "...\nrest\n{id}\n\n{nonce}\n{certs}"? served cert in certs?
    alt any check fails (or 404: no key / older server)
        C-->>C: stop. Nothing sent. "Couldn't verify the Jam server..."
    else verified
        C->>S: CreateRoom {room_name} or GET /v1/join/{token} (cert checked against the list again)
        S-->>C: session_id, ws_path
        C->>S: WebSocket upgrade /v1/rooms/{session_id}/ws
        S-->>C: challenge {nonce_s}
        C->>S: server_auth {nonce: new 32 random bytes}
        S-->>C: server_proof (context "ws", this session_id, certs)
        C->>C: same checks, against this socket's certificate
        alt fails, or the server closes (4001) instead
            C-->>S: close. No hello: name, avatar, channel and key never sent
        else verified
            C->>S: hello {join_token, public_key, signature over nonce_s, display_name, ...}
            S-->>C: welcome + state_snapshot
        end
    end
```

A client that has **pinned keys** for a server (the built-in servers always; a custom server when `jam.server_key` is set) makes the server prove it holds one of them before anything about the user reaches it. Without pinned keys (a custom server with no key) the client skips all of this and the server is shown as **unverified**: TLS only, exactly as before.

**Signed input** (UTF-8, `\n` = 0x0A), Ed25519 by the server's identity key:

```
unrecorded-jam-server-auth-v1\n{context}\n{server_id}\n{session_id}\n{nonce}\n{cert1,cert2,...}
```

| Field | REST pre-flight | Socket |
|---|---|---|
| context | `rest` | `ws` |
| session_id | `""` | the room's `session_id` (from the socket URL) |
| nonce | the client's, from `ServerAuthRequest` | the client's, from `server_auth` (not the server's challenge nonce) |
| server_id | the server's configured id (`eu-1`, `us-1`); the client requires its pinned id for built-in servers, any id for a custom server | same |
| certs | lower-case hex SHA-256 of the DER of each TLS leaf certificate the front end may serve now (0 to 4, newest first), read from Caddy's certificate storage | same |

**What the client checks**, in `JamServerAuth::Verify`, every failure fatal for that server: the proof is schema-valid; `public_key` is one of the pinned keys (current or next); `server_id` is the expected one; the signature verifies over the input rebuilt from *our* nonce, context and room; and on TLS the certificate we were actually served is in `tls_cert_sha256`. Built-in servers must also bind (an empty list is refused); a custom server may send an empty list (it can't see its certificates), and is then verified by key only. After a verified pre-flight, the CreateRoom or ResolveJoin response must come from a certificate in the same list.

**Domain separation.** The prefix differs from the hello's (`unrecorded-jam-v1\nhello\n`), so a server signature can never pass as a client hello or the reverse, the server key signs nothing else, and the context and room fields keep a REST proof from standing in for a socket proof or one room's for another's.

**Messages.** `POST /v1/server-auth` (`ServerAuthRequest` → `ServerAuthResponse`, both in `rest.schema.json`), the command `server_auth {nonce}` and the private event `server_proof` (both `$ref` `common.schema.json#/definitions/ServerProof`). `server_auth` is allowed once per socket, only before hello; a second one, or one after the handshake, gets the usual treatment (close 4001 before hello, `error bad_request` after).

**Compatibility (no protocol version bump):**

| Client | Server | Result |
|---|---|---|
| new, pinned | new, with key | verified |
| new, pinned | new without a key, or any server from before 0.3.0 | REST: 404; socket: close 4001 on `server_auth`. **Refused** ("Couldn't verify the Jam server…"), nothing sent. Never a fallback to plain hello |
| new, unpinned (custom server, no key) | any | unverified, TLS only, as before |
| old (before ADR-0190) | new, with key | works as before: it never sends `server_auth`, so it never sees `server_proof` (which its closed schemas would drop). It verifies nothing, as it never did |

Events are added only when the client asks for them, so no old client ever receives a field or type it doesn't know.

**The REST calls before the socket.**

| Call | Personal data | Protection |
|---|---|---|
| `GET /meta` (Auto's latency probe) | none | not signed: its answer only orders the built-in servers, and each still has to prove its key before it gets anything. A forged `/meta` can at worst make the client try the other built-in server first |
| `POST /v1/server-auth` | none (a random nonce) | it *is* the proof |
| `POST /v1/rooms` (room name), `GET /v1/join/{token}` (a room secret) | yes | only after a verified pre-flight on that server; the response's certificate must be one the proof vouched for. A failed server is skipped (Auto moves on to the next built-in one) |
| `ws_path` in those answers | | still checked by `JamLink::IsSafeWsPath`, and the socket is re-verified anyway |

## Join and late-join snapshot

```mermaid
sequenceDiagram
    autonumber
    participant G as Guest engine
    participant REST as Jam REST
    participant GW as Gateway
    participant OR as Orchestrator
    participant O as Others in the room
    G->>REST: GET /v1/join/{join_token}
    REST-->>G: session_id, room_name, ws_path
    G->>GW: WebSocket upgrade (no Origin, or an allowlisted one)
    GW-->>G: challenge {nonce, protocol: 1, server_time_ms}
    G->>G: sign "unrecorded-jam-v1\nhello\n" + session_id + "\n" + nonce + "\n" + public_key
    G->>GW: hello {join_token, public_key, signature, display_name, avatar_url?, channel_id?}
    GW->>GW: verify Ed25519, burn the nonce
    GW->>OR: join (Bus)
    OR->>OR: join token, denylist, capacity, clean the claims
    OR-->>GW: attach + welcome {participant_id, participant_token, is_host, limits}
    GW-->>O: participant_joined (seq n+1)
    GW-->>G: state_snapshot (seq n+1) incl. last 50 chat messages, within 1 s (FR-11)
    loop about every second
        O->>GW: playhead (from the host)
        GW-->>G: playhead (volatile, seq unchanged)
    end
    G->>G: seq > last + 1 on a state broadcast
    G->>GW: resync
    GW-->>G: state_snapshot (private)
```

## Host failover (FR-09)

```mermaid
sequenceDiagram
    autonumber
    participant H as Host
    participant GW as Gateway
    participant OR as Orchestrator
    participant E as Earliest joiner
    participant O as Other guests
    H-xGW: connection lost (or missed heartbeat)
    GW->>OR: disconnect
    OR-->>O: participant_left {reason: disconnected}
    Note over OR: host_id still names the host for the grace period (5 s, configurable)
    alt host reconnects with the same key in time
        H->>GW: new socket, signed hello
        OR-->>O: participant_joined, host unchanged
    else grace expires
        OR->>OR: earliest first-join among connected participants
        OR-->>O: host_changed {host_id: E, reason: failover}
        OR-->>E: host_changed + host_granted {host_token, message: "You're the DJ now"}
        E->>GW: playhead pulses resume
    end
```

A host that sends `leave` hands over immediately (`reason: host_left`), with no grace period. If nobody is left, `host_id` becomes null and the next participant to join becomes host (`reason: claimed`).

## Envelope

Every WebSocket text frame, in both directions, is one JSON object `{type, seq, ts, payload}` with no other keys (`envelope.schema.json`). Binary frames close the socket (4002).

| Field | Server → client | Client → server |
|---|---|---|
| `type` | event name (`events.schema.json`) | command name (`commands.schema.json`) |
| `seq` | the room's broadcast counter (below) | the client's own counter, from 1; echoed as `re_seq` |
| `ts` | server time in ms when sent | client wall clock in ms (never trusted) |
| `payload` | validated against the definition named by `type` | same |

**Server time** is epoch milliseconds from a monotonic clock anchored once at server start: it never steps backwards when NTP corrects the wall clock (ADR-0066). Every `*_ms` timestamp in payloads (`at_server_ms`, `server_time_ms`, `joined_at_ms`, …) is server time.

**seq rule (ADR-0066):**

| Kind | Messages | seq |
|---|---|---|
| State broadcast | `state_delta`, `chat_message`, `host_changed`, `participant_joined`, `participant_left`, `room_closed` | **+1** per message, per room |
| Volatile broadcast | `playhead`, `reaction_burst` | current value, not advanced |
| Private | `challenge`, `server_proof`, `welcome`, `host_granted`, `state_snapshot`, `ack`, `pong`, `error`, `join_token_rotated` | current value, not advanced |

The client's first `state_snapshot` sets its baseline. After that, a message with `seq > last + 1` means a state broadcast was missed: send `resync` and replace local state with the snapshot that comes back.

## Server → client events

| Event | Kind | Payload (see `events.schema.json` for every field) |
|---|---|---|
| `challenge` | private | `nonce` (32 bytes, base64url), `protocol: 1`, `server_time_ms` |
| `server_proof` | private | answers `server_auth` (ADR-0190): `server_id`, `public_key`, `tls_cert_sha256` (0 to 4 hex SHA-256), `signature` |
| `welcome` | private | `session_id`, `participant_id`, `participant_token`, `is_host`, `server_time_ms`, `limits` |
| `host_granted` | private | `host_token` (new; the old one is revoked), `reason`, `message` ("You're the DJ now") |
| `state_snapshot` | private | `room`: `session_id`, `name`, `host_id`, `participants`, `now_playing`, `queue` (≤ 200), `playback`, `recent_chat` (≤ 50, oldest first), `created_at_ms` |
| `state_delta` | state | one of `queue_add {item, index}`, `queue_remove {item_id}`, `queue_move {item_id, to_index}`, `now_playing {now_playing, playback}`, `playback {playback}` |
| `playhead` | volatile | `item_id`, `pos_ms`, `sampled_at_server_ms`, `server_received_ms`, `playing`; never sent back to the host |
| `reaction_burst` | volatile | `window_ms`, `reactions: [{emoji, count, from (≤ 10 ids)}]` |
| `chat_message` | state | `message: {message_id, participant_id, display_name, text, sent_at_ms}` |
| `host_changed` | state | `host_id` (or null), `previous_host_id`, `reason`: transfer, failover, host_left, claimed |
| `participant_joined` | state | `participant` (not sent to the joiner itself) |
| `participant_left` | state | `participant_id`, `reason`: left, disconnected, kicked |
| `ack` | private | `re_seq` |
| `pong` | private | `ping_id`, `client_ts` (echo), `server_time_ms`, `server_wall_ms`, `server_mono_ms` |
| `error` | private | `code`, `message`, `re_seq?`, `retry_after_ms?` |
| `room_closed` | state | `reason`: expired, shutdown; sockets close with 4004 right after |
| `join_token_rotated` | private | `join_token` (to the host) |

**Playback** is `{status, item_id, pos_ms, at_server_ms}`. While `playing`, the position at server time t is `pos_ms + (t − at_server_ms)`. An `at_server_ms` in the future is a scheduled start: play, seek and skip start `limits.transition_lead_ms` (750 ms by default, at least 500 ms) after the server received them. A skip arrives as `queue_remove` (the head) followed by `now_playing`.

## Client → server commands

| Command | Who | Payload | Answer |
|---|---|---|---|
| `server_auth` | optional, before hello, once (ADR-0190) | `nonce` (32 fresh random bytes, base64url) | `server_proof`; a server without an identity key closes 4001 |
| `hello` | first frame (after `server_auth` if any) | `protocol`, `join_token`, `public_key`, `signature`, `display_name`, `avatar_url?`, `channel_id?`, `host_token?` | `welcome` + `state_snapshot`, or `error` + close |
| `ping` | anyone | `ping_id`, `client_ts` (local monotonic ms) | `pong` (answered by the gateway) |
| `resync` | anyone | `{}` | `state_snapshot` |
| `queue_add` | anyone (FR-04) | `track: {video_id, title, artist, album?, duration_ms, thumbnail_url?}`, `cmd_id?` | `ack`; `queue_full` at 200 (FR-13) |
| `queue_remove` | host (FR-05) | `item_id` | `ack` |
| `queue_move` | host (FR-05) | `item_id`, `to_index` (clamped) | `ack` |
| `playback` | host (FR-05/06) | `action`: play, pause, seek, skip; `pos_ms?`; `from_item_id?` (skip only if that item is current) | `ack` |
| `playhead` | host | `item_id`, `pos_ms`, `sampled_at_server_ms`, `playing` | none (ignored if `item_id` isn't current) |
| `reaction` | anyone (FR-07) | `emoji` from the fixed set of 12 | none; `rate_limited` past 10 burst / 3 per s |
| `chat` | anyone (FR-08) | `text` (1 to 500 characters), `cmd_id?` | `ack`; `rate_limited` past 5 burst / 1 per s |
| `transfer_host` | host | `to_participant_id` | `ack` |
| `kick` | host (FR-14) | `participant_id` | `ack`; the target gets `error denied` and close 4003 |
| `rotate_join_token` | host | `{}` | `ack` + `join_token_rotated` |
| `leave` | anyone (FR-12) | `{}` | close 1000 |

Host-only commands from anyone else get `error forbidden`. A frame that fails validation after the handshake gets `error bad_request` and the socket stays open; before the handshake it closes the socket.

**Retries (ADR-0239).** `error internal` means the server couldn't finish the command and may or may not have saved it. The client sends a command again (a new frame, after `retry_after_ms`, at most twice) only when a second application ends in the same state: `queue_remove`, `queue_move`, `transfer_host`, `kick`, `playback` play/pause/seek, skip with `from_item_id`, and `queue_add` or `chat` that carry a `cmd_id` (8 to 64 base64url characters, unique per participant). The server records each `cmd_id` (the room's last 256) in the same write as the change, and a command re-sent under a known one is acked again without being applied. Servers up to 0.4.0 don't know `cmd_id` and answer `bad_request` (`unknown property`) without applying anything; the client then sends the command without it and stops adding it on that socket, and such a command is never re-sent. A `resync` answered with an error is asked for again after `retry_after_ms`; after three refusals in a row the client reconnects.

## Close codes

| Code | Meaning |
|---|---|
| 1000 | left |
| 1009 | frame over 16 KiB |
| 4000 | no hello within the handshake timeout (10 s) |
| 4001 | handshake failed (bad signature, wrong host token, room full, unsupported protocol, invalid hello; also `server_auth` to a server without an identity key, or a second `server_auth`) |
| 4002 | protocol violation (binary frame) |
| 4003 | kicked, or denylisted on rejoin |
| 4004 | room closed or not found (also a wrong join token: the two are indistinguishable on purpose) |
| 4005 | replaced by a newer connection with the same key |
| 4008 | frame flood (per-socket budget, 60 burst / 30 per s) |
| 1006 (no close frame) | the server terminated the socket: a missed heartbeat, or a slow reader whose unsent buffer passed the cap (a close frame would queue behind that backlog, so none is sent; ADR-0238) |

## REST contracts

JSON over HTTPS, bodies at most 16 KiB, `Content-Type: application/json`, `Authorization: Bearer <token>` where needed. No CORS headers are ever sent, and a request carrying an `Origin` outside the configured allowlist gets 403 `origin_denied`. Errors are `{error: {code, message, retry_after_ms?}}` (`rest.schema.json#ErrorResponse`).

| Call | Auth | Request → response | Status |
|---|---|---|---|
| `POST /v1/rooms` (CreateRoom, FR-01) | none, 5 per IP then 1 per minute | `{room_name?}` → `{session_id, join_token, host_token, ws_path, join_path, idle_ttl_ms}` | 201 |
| `GET /v1/join/{join_token}` (FR-02) | the token | → `{session_id, room_name, ws_path, participant_count, protocol}` | 200 / 404 |
| `POST /v1/rooms/{id}/queue` (AddToQueue, FR-04) | participant or host token | `{track}` → `{item}` | 201 / 409 queue_full |
| `POST /v1/rooms/{id}/skip` (FR-05) | host token | `{from_item_id?}` → `{now_playing, playback}` | 200 / 403 |
| `POST /v1/rooms/{id}/transfer-host` | host token | `{to_participant_id}` → `{host_id}` | 200 / 404 |
| `POST /v1/rooms/{id}/drift` (11.6.4, optional, added 2026-11-27) | participant or host token, 3 burst / 1 per 5 s | `DriftReportRequest {samples: [{item_id, drift_ms, applied_skew_ms?, sampled_at_server_ms}]}` (1 to 20) → `{accepted}` (samples about the current track) | 202 / 401 / 429 |
| `GET /meta` (FR-15) | none | → `{service, server_version, protocol_versions, server_time_ms, limits, reactions}` | 200 |
| `POST /v1/server-auth` (ADR-0190) | none, REST bucket | `{nonce}` → `ServerProof` (context `rest`) | 200 / 404 without an identity key |
| `GET /healthz` | none | → `{ok: true}` | 200 |

Share links are `unrecorded://jam/{join_token}` (ADR-0048). The `session_id` is not a secret but is useless without the join token.

## Identity and security

- **Per-install Ed25519 key** (ADR-0063). The public key is sent raw (32 bytes, base64url); the server proves possession with the signed challenge and derives `participant_id = base64url(SHA-256("jam-pid\n" + session_id + "\n" + public_key)[0..16])`.
- **Signed input:** `unrecorded-jam-v1\nhello\n{session_id}\n{nonce}\n{public_key}` (UTF-8, `\n` = 0x0A). The nonce is single-use and dies with the connection; binding the session id stops cross-room replay.
- **Self-asserted claims:** display name (cleaned, 1 to 64 code points), avatar URL (kept only for https on `*.ytimg.com` / `*.ggpht.com`), channel id (kept only as `UC` + 22). Show them as claims.
- **`host_token`** (256-bit) from CreateRoom; the creator presents it in its first hello to claim the seat, which binds it to that key. It is rotated on every transfer and failover. **`participant_token`** (256-bit, per connection) authorises REST calls as that participant. Only hashes are stored server-side.
- **Join links** are 128-bit random tokens, separate from `session_id`, rotatable by the host. Rotation keeps out *new* keys only: a key the room already admitted may reconnect with the link it joined with for as long as the room lives (M10-46, ADR-0175; see "Which link admits whom" below).
- **Denylist (FR-14):** kick denylists the key in that room and drops it from the admitted set. A new key can still use the current link, hence `rotate_join_token`.

### Which link admits whom (M10-46)

```mermaid
flowchart TD
    H["signed hello<br/>(key verified, join_token)"] --> C{"join_token is the<br/>current link?"}
    C -- yes --> D{"key denylisted?<br/>(kicked, FR-14)"}
    C -- no --> K{"this key was admitted<br/>with exactly this link?"}
    K -- yes --> D
    K -- no --> X1["error not_found, close 4004"]
    D -- yes --> X2["error denied, close 4003"]
    D -- no --> W["welcome; remember (key, SHA-256 of the link)"]
```

The server keeps, per room, the participant id (derived from the verified key) and the SHA-256 of the join token each key last joined with, least recently admitted first, at most 500 entries (keys in the room right now are never evicted). Nothing changes on the wire: a guest's client simply keeps presenting the link it joined with, and the host's client switches to the new link it gets in `join_token_rotated`. `GET /v1/join/{old}` still answers 404, and an old link never admits a key that hasn't used it.
- **Rate limits** (doc §13): reactions 10 burst / 3 per s, chat 5 burst / 1 per s, queue adds 10 burst / 1 per 2 s, host pulses 5 burst / 4 per s, pings 20 burst / 10 per s, any frame 60 burst / 30 per s, REST 30 burst / 5 per s per IP.
- Server-side hardening (compression off, size caps, timeouts, Origin checks, …): SECURITY.md, "M10 (server)".

## Schemas and codegen

The schemas are draft-07 using a **closed keyword subset** (ADR-0065): `type`, `properties`, `required`, `additionalProperties`, `items`, `minItems`, `maxItems`, `enum`, `const`, `minLength`, `maxLength`, `pattern`, `minimum`, `maximum`, `oneOf`, `$ref` to `#/definitions/…` (same file or `common.schema.json#/definitions/…`), plus `$schema`, `$id`, `title`, `description`. Every object is closed (`additionalProperties: false`). In `events.schema.json` and `commands.schema.json`, lower snake_case definition keys are message types; PascalCase keys are helpers.

```powershell
cd server\jam
npm run gen          # regenerate protocol/jam/generated/jam-types.ts after a schema change
npm run gen:check    # fails if the generated file is stale (also runs in npm test)
```

### C++ validation with valijson (implemented in 10.6: `engine/*/Jam/JamProtocol`)

The engine already links valijson. The plan for `JamClient`:

1. Load the five schema files at startup (embed them as resources at build time, from `protocol/jam/schemas/`), one `valijson::Schema` per definition the client needs. Use `valijson::SchemaParser` (draft 7) with a fetch callback that resolves `common.schema.json` and `envelope.schema.json` from the embedded set, and nothing else (no file or network fetches).
2. Inbound frame: parse with the engine's bounded `ParseJson` (depth and size limits), validate against `envelope.schema.json#/definitions/ServerEnvelope`, look `type` up in a fixed table of event names (the keys in `SERVER_EVENT_TYPES` of `jam-types.ts`), then validate `payload` against `events.schema.json#/definitions/<type>`. Unknown types are dropped and logged by name only.
3. Outbound commands: validate against `commands.schema.json` in debug builds and tests, so a client bug shows up before the server rejects it.
4. Tests: every frame in `protocol/jam/examples/server-valid.json` must pass and every `client-invalid.json` frame must fail the client's own outbound check, the same examples the server tests use.
5. If valijson rejects something the server accepts (it implements the full spec), the schema is wrong: fix the schema, regenerate, and both sides follow.

### Versioning

`hello.protocol` carries the client's version; this server speaks 1 and answers anything else with `error unsupported_protocol` and close 4001. `GET /meta` lists `protocol_versions`, so a client can check before connecting. A breaking change bumps the number and the server keeps both until old clients are gone; additive optional fields don't need a bump on the server side, but because every object is closed, **clients must be updated before the server sends a new field** (or the server adds fields only under a new protocol version).

## Tasks (from the plan)

- [x] 10.1.1 Schemas for envelope, events and commands
- [x] 10.1.2 REST contracts
- [x] 10.1.3 TS type generation (`gen-types.ts`); valijson validation in C++ (`JamProtocol`, 10.6), tested on every example frame
- [x] 10.3 Identity and security (keypair handshake, `host_token`, join tokens, denylist, rate limits, ADR-0063)
- [x] Server authentication (2026-11-28, ADR-0190): per-server Ed25519 identity keys pinned in the app, REST pre-flight and `server_auth`/`server_proof` before hello, bound to the TLS certificate

## Open questions

- Payload fields come from our reading of the doc's §9 (the design doc itself is not in the repository); review them against it if it resurfaces.
- Whether display names should carry a short key fingerprint in the UI to make impersonation visible (UI decision, 10.7).
