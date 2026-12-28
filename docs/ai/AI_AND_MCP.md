# AI & MCP: listening intelligence (plan v2, audited)

> **When to read this:** working on listening history, stats/Liner Notes, the MCP server, the in-app assistant, or anything that lets an AI read data or act in the app. **The rules in this doc are mandatory. The audit closed specific loopholes, and each rule says which.**

**Status:** Recorder done (Phase 5.9, history import 5.9.6). Phase 13: StatsService, MCP server, transport and shim, tools, ConsentGate, AI panel and client setup **implemented** on `phase/13-mcp` (see "Implementation status" in §2); the built-in assistant (13.7) and Liner Notes (13.8) on `phase/13-assistant` (§3, §4).
**History:** v1 draft (2026-11-25) → strict principal-engineer audit (5 blockers, 16 major, 10 minor) → **v2 (this doc)**, with every finding addressed. Audit IDs (B1…, M1…, m1…) are cited inline.

## What the user asked for

Connect the app to an AI of the user's choice. The app keeps a database of what they play (tracks, artists, playtime), and through MCP the AI can:
- generate a year-in-review (**"Liner Notes"**: a neutral name, because "Wrapped" is Spotify's and "Recap"/"Rewind" are YouTube's (M16); trademark clearance with 9.11.1)
- find new artists and songs that suit their taste
- control the queue with songs it picks

## Threat model, stated honestly (B1)

Every title, artist name, playlist name, description and search result comes from untrusted third parties, so **an AI that reads them can be prompt-injected.** We can't make an external model ignore injected text. What we can do:
- **limit what any AI is able to do:** no account writes in the MVP, budgets, validation
- **make everything visible:** consent shows app-computed effects; an activity log records every call
- **make it reversible:** one-step undo of every AI queue write (`queue_add`, `queue_replace`); `playback_control` (play, pause, skip) has nothing to undo

An external client's model may also pass our tool output to its other tools (web fetch and so on). We disclose that and can't control it (B2).

## Architecture

```mermaid
flowchart LR
    subgraph App["Unrecorded app process"]
        PB["Audio engine<br/>rendered media clock"] -->|"History events<br/>(instance id, media ms)"| HR["HistoryRecorder<br/>(P5.9)"]
        HR -->|single writer thread| DB[("listening.db<br/>SQLite, WAL")]
        DB --> ST["StatsService"]
        ST --> TL["Tool layer<br/>schema-validated,<br/>sanitised output"]
        IT["InnerTube<br/>AI token buckets"] --> TL
        Q["QueueModel<br/>revisioned"] <--> TL
        TL --> GATE{"ConsentGate<br/>budgets, diff,<br/>undo snapshot"}
        GATE <--> UI["Qt consent dialog,<br/>activity panel, undo"]
        TL --> MCP["MCP core<br/>JSON-RPC 2.0,<br/>pinned spec"]
        MCP <--> PIPE["Named pipe<br/>FIRST_PIPE_INSTANCE,<br/>DACL, no remote"]
        AST["Built-in assistant<br/>(MCP host, P13.7)"] <--> MCP
    end
    SHIM["unrecorded-mcp.exe<br/>verifies server PID,<br/>image + signer"] <--> PIPE
    EXT["External AI client<br/>(paired, revocable)"] <-->|stdio| SHIM
    AST <-->|"HTTPS or loopback only,<br/>no redirects"| LLM[("Provider<br/>(per-provider consent)")]
```

## 1. Listening history (Phase 5.9)

### Definition of a play (M6)

```mermaid
stateDiagram-v2
    [*] --> Open: PlaybackStarted (new play-instance id)
    Open --> Open: Progress (+rendered media ms)
    Open --> Open: Checkpoint every 15s (crash durability)
    Open --> Paused: Paused / device lost / system suspend
    Paused --> Open: Resumed
    Open --> Closed: Ended / Skipped / Replaced / Stopped
    Paused --> Closed: Stopped or idle > 30 min
    Closed --> [*]: classify: completed / skipped / sampled
```

- **Key:** a **play-instance id**, never `video_id`, so repeat-one and replays don't merge.
- **`listened_ms`** = media time actually **rendered to the device** for that instance:
  - Crossfade: each track counts its own overlap.
  - RateController (±2%): counts media time, not wall time.
  - Jam hard seeks: not counted as user seeks.
  - Device lost, silence or suspend (`PBT_APMSUSPEND`): counting stops.
- **Clocks:** durations use a **monotonic** clock. Each row stores the UTC start **and** the local UTC offset, so "day" and "late-night" stats survive DST and travel. Wall-clock jumps are ignored.
- **Classification** (tested):
  - **completed:** ≥ 80% of duration, or reached the natural end
  - **sampled:** < min(30s, 50% of duration), a relative rule so short tracks aren't penalised
  - **skipped:** user skip before completion
- **Flags per row:** `source_context` (playlist/album/radio/search/**AI:<client id>** (m9)/Jam), `offline`, `jam`, `clock_source` (native or fallback-estimated: fallback uses reported position deltas capped by wall time), `app_version`.
- **Crash durability:** the in-progress row is checkpointed every 15s and closed on next start (`closed_by = recovery`).
- **Identity (M10):**
  - Canonicalise ATV and OMV counterparts (song vs. music video ids) using the `next` counterpart mapping.
  - Multi-artist tracks give **full credit to each artist**; "Various Artists" is excluded from top artists.
  - Titles are stored latest-wins, plus `first_seen`.
- **Account attribution (1.7.3, ADR-0130):** each account identity (Google account index, or brand account) has its **own** `listening.db` (`listening-<key>.db`; the default identity keeps `listening.db`). Plays are recorded into the database of the identity that was active when the play started; a switch ends the open play first. Stats, Liner Notes and the one-time import never mix identities, and "delete all" deletes the active identity's history only.
- **Privacy:**
  - **Incognito plays and paused-recording periods are never written** (B2). A test proves no tool can return them.
- **Backfill (M11), done (5.9.6, `HistoryBackfill`, ADR-0120):**
  - One-time import of `FEmusic_history` into a separate `imported_history` table (timestamps are just buckets like "Today"). It sits beside recorded plays and never merges with them; `also_recorded` flags tracks that also have a recorded play.
  - Excluded from playtime and Liner Notes, and labelled ("from YouTube Music" on the History page). **StatsService must not read `imported_history`** except as an explicitly labelled count.
  - **The user starts it** (History page button, `ytm-cli history-import`); it never runs by itself. Pages one request at a time through `MusicApi` (RateLimiter), hard cap 20 pages, progress committed with each page (resumable), `done` is final and survives "delete all".

```mermaid
stateDiagram-v2
    [*] --> NotStarted
    NotStarted --> InProgress: user clicks Import; page 1 stored
    InProgress --> InProgress: next continuation stored (one request each)
    InProgress --> InProgress: cancel or crash, then resume from the stored token
    InProgress --> Done: no continuation, or 20-page cap
    Done --> Done: Run() refuses; Delete all keeps the marker
```

### Storage: SQLite (ADR-0011, M7, M9)

- **Pinned amalgamation** from sqlite.org, SHA3-256 verified, through the dependency gate.
- **Build flags:** `SQLITE_DQS=0`, `SQLITE_OMIT_LOAD_EXTENSION`, `SQLITE_DEFAULT_FOREIGN_KEYS=1`, `SQLITE_OMIT_DEPRECATED`, `SQLITE_OMIT_SHARED_CACHE`, `SQLITE_DEFAULT_MEMSTATUS=0`, `SQLITE_LIKE_DOESNT_MATCH_BLOBS`, a reduced `SQLITE_MAX_EXPR_DEPTH`, `SQLITE_TRUSTED_SCHEMA=0`. No FTS, session or rtree.
- **Runtime:** `SQLITE_DBCONFIG_DEFENSIVE=1`, `sqlite3_limit` on SQL length, prepared statements only. **Never opens a user-supplied database file.**
- **Single writer thread** (never audio or GUI). WAL, `synchronous=NORMAL`, `busy_timeout`.
- **Migrations:**
  - Schema version lives in `user_version`, with a `VACUUM INTO` backup before each transactional migration.
  - A schema newer than the app knows opens read-only.
- **Corruption:** `quick_check` at startup. On failure, quarantine the file, start fresh, and **tell the user**.
- **Indexes:** `plays(started_at)`, `plays(canonical_video_id, started_at)`. Stats read rollups.
- **Budget:** Liner Notes computed in **< 200 ms for 100k plays** (perf test). Size cap with a warning.
- **Encryption at rest (M9):** decision in ADR-0011. **Accept plaintext** under the user-profile ACL, the same as the browser history this data mirrors. Mitigations:
  - BitLocker guidance in Settings
  - excluded from diagnostic bundles and crash dumps
  - revisit SQLCipher (via the gate) if users ask

### Retention, deletion, export (M8, m7)

| Data | Default retention | On "delete range or all" |
|---|---|---|
| Raw `plays` | 2 years (setting) | Deleted (single play, range or all) |
| In-memory open plays | Until the play ends | Dropped, so a 15 s checkpoint can't write the deleted play back |
| `tracks` / `artists` / `track_artists` | While a play references them | Rows no remaining play references are deleted |
| Daily rollups | Coarsened to **monthly per-artist** after the raw period (own setting) | Rebuilt from the plays that remain and ended normally (`closed_by='end'`, as the stats count them; an open play's checkpoint and a crash-recovered play are left out, ADR-0235), orphans deleted |
| `ai_actions` audit log | 90 days | Deleted |
| Migration backups (`listening.db.v<N>.bak`) | Last 2 | Deleted on every deletion |
| Quarantined copy (`listening.db.corrupt`, `-wal`, `-shm`) | Until the user deletes history | Deleted on every deletion |
| Chat transcripts | **Not stored** (opt-in, 30 days) | Deleted |

After any deletion (M6 pass): orphan purge, then WAL checkpoint, `VACUUM`, checkpoint again (so the WAL doesn't keep old pages), with `secure_delete` on. The `.bak`/`.corrupt` copies still hold the deleted plays, so they go too. `VACUUM INTO` binds its path as a parameter, and the database path reaches SQLite as UTF-8. Export is JSON/CSV with a documented schema.

```mermaid
flowchart LR
    DEL["DeletePlay / DeleteRange / DeleteAll"] --> OPEN["drop matching open plays<br/>(in memory)"]
    OPEN --> PLAYS["delete plays<br/>rebuild touched rollups"]
    PLAYS --> ORPH["delete orphan tracks,<br/>track_artists, artists, rollups"]
    ORPH --> VAC["checkpoint, VACUUM,<br/>checkpoint (secure_delete)"]
    VAC --> FILES["delete .corrupt and .bak copies"]
```

**Defaults:**
- **Recording is ON**, with a clear first-run notice and one-click off.
- **MCP is OFF.**
- **The assistant is OFF.**

## 2. MCP server (Phase 13)

### Implementation status (2026-11-27, `phase/13-mcp`: 13.1 to 13.6, 13.9)

![An AI write through the shim, the pipe, the tool layer and the ConsentGate](../diagrams/mcp-consent-flow.svg)

```mermaid
sequenceDiagram
    participant C as Claude Code / Desktop
    participant S as unrecorded-mcp.exe
    participant P as McpPipeServer
    participant V as McpService
    participant M as McpSession
    participant T as MusicToolset
    participant G as ConsentGate
    participant U as Ai dialog (QML)
    C->>S: spawn, stdin: initialize
    S->>P: connect (SECURITY_IDENTIFICATION)
    S->>S: server PID → Unrecorded.exe next to me, same user/session, my signer
    S->>V: hello {credential}
    V->>V: client = shim's verified parent (image + signer)
    alt not paired
        V->>U: "New AI app: claude.exe (Anthropic, PBC)"
        U-->>V: Allow (after 700 ms)
        V-->>S: paired + credential (DPAPI)
    end
    S-->>C: relay: initialize result (2025-11-25)
    C->>M: tools/call queue_add
    M->>T: (TaskPool) validate, resolve ids, revision
    T->>G: WriteProposal (canonical titles, before/after)
    G->>U: consent (Deny focused)
    U-->>G: Allow once
    T->>T: InsertUpcoming(expected revision), undo record
    M-->>C: structuredContent {applied, revision}
```

| Item | State | Where |
|---|---|---|
| 13.1 StatsService | Done. Own read-only connection, one rollup scan aggregated in C++, discovery, streaks, most-played day, personality, "exclude AI plays". 44 ms / 100k plays (release), budget 200 ms | `engine/*/Stats`, ADR-0111, PERFORMANCE.md |
| 13.2 MCP core | Done. Own JSON-RPC 2.0, **pinned 2025-11-25** (ADR-0110; 2026-07-28 is current but stateless, dual-era clients fall back on our −32601), negotiation, ping, cancel, progress, cursors, resources (+templates), prompts, structuredContent/outputSchema, isError, limits; no batches/sampling/elicitation/roots. A message whose `jsonrpc` isn't the string `"2.0"` (a number included) gets −32600 Invalid Request, with its id when the id is a string or integer, else null (ADR-0236). Golden transcript + 20k-message mutation fuzz in ctest | `McpServer.h`, `tests/fixtures/golden/mcp/core.transcript` |
| 13.3 Transport | Done. Pipe `unrecorded-mcp-<SID>-<session>[-<home hash>]`, FIRST_PIPE_INSTANCE + squat alert, owner-only DACL + medium label, remote/other-user/other-session/non-shim clients refused. Shim: static CRT, hardened, verifies server image/session/user/signer before a byte, DPAPI credential, clear −32000 error when the app isn't reachable. Pairing binds the credential to the verified parent image + signer | `McpPipeServer`, `McpService`, `McpPairingStore`, `mcp-shim/`, ADR-0114 |
| 13.4 Tools | Done. 13 tools (table above), 4 prompts, 2 resource templates; valijson inputs, ids resolved before writes, sanitised structured output ≤ 8 KB, `exclude_known` filtered locally, shared no-wait AI InnerTube bucket + search caps | `MusicTools`, `EngineToolHost`, ADR-0112 |
| 13.5 ConsentGate | Done. App-computed diff, Deny default, 700 ms lock (engine + UI), timeout = deny, one pending prompt per client, 3-denial lockout, rolling grants (never `queue_replace`/empty/Jam), Jam guests refused, hosts always prompted with a warning (role from `Events::JamChanged` through `IJamRoleSource`; connecting/reconnecting or an unknown seat counts as guest), revisions and undo, tray notice | `ConsentGate`, `app/qml/ai/*` |
| 13.6 Activity panel | Done. Settings > AI: activity with undo, grants, per-client switches, forget, "Disconnect all AI", "AI sessions don't train my recommendations" (default on: AI plays aren't reported), exclude AI plays from stats, share playlist names (off). Activity is in memory for now (ADR-0113, M13-20) | `AiBridge`, `AiPage.qml` |
| 13.9 Client setup | Done. Claude Desktop JSON, `claude mcp add --transport stdio --scope user …` and a generic stdio entry, each with the absolute shim path, copy button | `McpClientConfig`, `AiPage.qml` |
| 13.10 (MCP half) | Done: SECURITY.md "M13 (MCP)" M13-01…21, injection catalogue, squat / wrong-signer / remote tests | SECURITY.md |

**For the assistant (13.7):** call `AiBridge::Shared().Registry->Call(name, args, ctx)` with `ctx.Caller.Kind = AiCallerKind::Assistant` and your turn id in `ctx.TurnId`; writes go through the same `ConsentGate` and appear in the same activity panel.

**Not done here:** `ai_actions` persistence (M13-20); history-free search (M13-09); the MCP Inspector CI job (m8) and a libFuzzer target (the same entry point is mutation-fuzzed in ctest instead); the optional LIVE red-team run.

### Protocol (M4, M5, ADR-0012)

- **Implementation:** our own JSON-RPC 2.0 + MCP. It reuses `ParseJson` (1 MB per message, depth 64) and valijson, is **fuzzed** (libFuzzer `/fsanitize=fuzzer`) and passes **golden conformance transcripts** in ctest. The MCP Inspector / conformance suite runs in a sandboxed CI job; it's a CI-only tool, but still pinned and audited (m8).
- **Spec:** pinned to one revision (the latest stable at implementation, recorded in the ADR). Version negotiation: reply with ours, or close.
- **Supported:**
  - `ping`
  - `notifications/cancelled` (actually aborts InnerTube work)
  - progress tokens for slow tools
  - opaque-cursor pagination
  - `resources/templates/list`
  - tool results use `structuredContent` + `outputSchema`; failures return `isError: true`; protocol errors use −326xx codes
- **Not supported:**
  - JSON-RPC batching
  - **sampling, elicitation, roots and experimental features.** Sampling would amplify injection, and consent never goes through a client-mediated UI.
- **Limits:**
  - 4 concurrent connections
  - per-connection request rate limit
  - every tool call runs on the TaskPool, never on the GUI thread

### Transport and pairing (B3, M15, ADR-0013)

```mermaid
sequenceDiagram
    participant C as AI client
    participant S as unrecorded-mcp.exe (shim)
    participant A as App (pipe server)
    participant U as User
    C->>S: spawn (stdio)
    S->>A: connect \\.\pipe\unrecorded-mcp-<SID>
    S->>S: GetNamedPipeServerProcessId → verify image path, same session, Authenticode signer
    S->>A: hello {pairing credential or none, parent process image + signer}
    alt first time
        A->>U: "New AI client: <verified parent image, signer>. Allow?"
        U-->>A: Approve (or deny)
        A-->>S: per-client credential (DPAPI-stored by shim, revocable)
    end
    A-->>S: session open (MCP initialize proceeds)
```

- **Server:**
  - The pipe is created with `FILE_FLAG_FIRST_PIPE_INSTANCE`, an explicit DACL (owner SID only; Network, Anonymous and Everyone denied), `PIPE_REJECT_REMOTE_CLIENTS`, and a medium-IL label.
  - **If creation fails because the pipe already exists, that's a squatting security event:** alert the user, no silent fallback.
- **Shim:**
  - Verifies the server process before sending a byte.
  - Never starts the app itself; it returns a clear MCP error.
  - Built without Qt, with static CRT, `HardenProcess()` and `/DEPENDENTLOADFLAG`. Never loads DLLs from its CWD. Signed. Per-user install, **not on PATH**.
  - The client config snippet uses an absolute path.
- **Identity:** `clientInfo.name` is self-reported, so it's a display hint only. Consent and the activity log show the **verified parent-process identity**. Pairing is per client and revocable.
- **Honest limit:** same-user malware can replace the shim or talk to the app directly. Pairing raises the bar; it doesn't make that impossible.
- **"Disconnect all AI" (m3):** closes the listener, revokes every pairing and cancels in-flight calls. There's also a per-client off switch.

### Tools (MVP)

| Tool | Kind | Notes |
|---|---|---|
| `get_listening_summary(period)` | read | `period` enum. Stats from rollups |
| `get_top_artists(period, limit)` / `get_top_tracks(period, limit)` | read | `limit` 1–50 |
| `get_recent_plays(limit)` | read | Never includes incognito plays |
| `get_library_overview()` | read | **Counts only.** Playlist names only if the user opts in (m2) |
| `search_catalog(query, type)` | read | ≤ 100 chars, plain text (control and zero-width chars rejected), per-turn and per-minute caps on a dedicated bucket under the global RateLimiter, every query shown in the activity log. No-history search if InnerTube supports it (B2, M12) |
| `get_related_artists(artist_id, exclude_known)` / `get_artist_top_songs(artist_id, exclude_known)` | read | `exclude_known` filtered on our side (m6) |
| `get_now_playing()` / `get_queue()` | read | `get_queue` returns a `revision` |
| `queue_add(video_ids, position, expected_revision)` | **write** | ≤ 50 ids, position within bounds |
| `queue_replace(video_ids, expected_revision)` | **write** | **Never session-grantable** |
| `playback_control(action)` | **write** | play/pause/next/previous |

- **Removed from the MVP (B2):** `create_playlist`, `like_track`. They're exfiltration channels (a public playlist with a free-text title) and account writes.
- **If they ever return (post-MVP):**
  - privacy is **always PRIVATE**, not a parameter
  - the title is an app template the user edits in the consent dialog
  - no description field
  - ≤ 200 items, 5 per day
  - like/unlike capped per day

**Input validation (M2):**
- Every input is validated with valijson against the exact schema published as `inputSchema`.
- `video_id` must match `^[A-Za-z0-9_-]{11}$`. Browse and artist ids must match an allowlisted prefix pattern.
- Before a write, every id is **resolved and confirmed to be a playable music track**. Unknown ids are rejected and never forwarded.

**Output sanitisation (M1):**
- Third-party strings appear only in **structured fields**, never in prose we write.
- They're stripped of control, bidi-override and zero-width characters, newlines are collapsed, and length is capped (titles 200).
- **No lyrics or descriptions in the MVP.**
- Tool descriptions state that field values are untrusted data.
- Annotations (`readOnlyHint` and others) are set correctly, but treated as hints, not controls.
- Results are paginated and capped at about 8 KB each.

**Prompts:** `liner_notes(period)`, `discover_artists(count)`, `discover_songs(mood)`, `build_queue(vibe, minutes)`.
**Resources:** `unrecorded://stats/{period}`, `unrecorded://liner-notes/{year}`.

### Consent gate (B1, m4, m5)

```mermaid
flowchart TD
    W[AI write call] --> V{Schema valid,<br/>ids resolved,<br/>revision matches?}
    V -- no --> R[Reject with error]
    V -- yes --> J{In a Jam?}
    J -- guest --> R
    J -- host --> G
    J -- no --> G{Active grant for<br/>this tool + client<br/>with budget left?}
    G -- "yes (queue_add, playback_control)" --> X[Apply, log; a queue write keeps an undo record and shows a toast with Undo]
    G -- no --> P{Pending prompts<br/>for client < 1?}
    P -- no --> R
    P -- yes --> D["Consent dialog<br/>app-computed diff (canonical titles)<br/>Deny default, 700ms button lock,<br/>timeout = deny"]
    D -- Deny --> C{3 denials in 5 min?}
    C -- yes --> SUS[Suspend client until re-enabled]
    C -- no --> R
    D -- Allow once / budgeted grant --> X
```

- **Session grants:** one tool, one client, with a budget (`queue_add` ≤ 30 tracks per 15 min; `playback_control` ≤ 20 actions per 15 min). Only those two tools are grantable. **No grant is offered for `queue_replace` or for anything that would empty the queue.**
- **The dialog shows the app's own computed effect:** the track list from canonical metadata, the count, and the before/after queue diff. **Never the AI's free text as a reason.**
- **Jam (M3):** guests can't use AI writes. For a host, the dialog warns that the change affects all participants. `playback_control` is refused for guests.
- **Concurrency (M3):** writes need `expected_revision`, so a stale AI view can't clobber the user's edits.
- **Undo:** each queue write keeps an undo record, with one-step undo from the toast and the activity panel. `queue_add` undo removes the AI's own items, at any time. `queue_replace` snapshots the queue first: while the queue is untouched undo restores it exactly; once playback has only moved on (the next song started) the replaced songs go back after the current song and the AI's songs that haven't played yet are removed; after the user edits the queue it can't be undone and the entry stops offering Undo. The newest 20 writes keep a record; older entries stop offering Undo. `playback_control` is logged but not undoable.
- **Minimised or tray:** a toast opens the dialog. **A toast button never approves.**
- **Accessibility:** full keyboard support and `Accessible.name` on the dialog and the panel.
- **Recommendations (M12):** a setting, on by default, stops AI-sourced plays from being reported to YTM ("AI sessions don't train my recommendations"). AI plays can also be excluded from Liner Notes.
- **Logs (m1):** only the method and tool name by default. Never arguments or results, because they contain history.

## 3. Built-in assistant (Phase 13.7) (B4, M13, M14)

**Status: done on `phase/13-assistant`** (engine `engine/*/Assistant`, app `AssistantBridge` + `AssistantPage.qml`; ADR-0121 to ADR-0125; security pass "M13 (assistant)" in SECURITY.md). Animated flow: [`docs/diagrams/assistant-turn.svg`](../diagrams/assistant-turn.svg).

```mermaid
sequenceDiagram
    participant U as User (AssistantPage)
    participant S as AssistantService (own pool)
    participant P as Provider (HTTPS or 127.0.0.1)
    participant T as ToolRegistry (shared)
    participant G as ConsentGate (shared)
    U->>S: Send(text)
    S->>S: gates: enabled, consent v1, endpoint rule, key, spend caps
    S->>P: POST (key in a header, no redirects, 10 s connect / 60 s idle)
    P-->>S: SSE stream (own capped parser)
    S-->>U: SafeMarkdown text deltas
    alt tool_use (at most 8 per turn)
        S->>T: Call(name, args, caller = assistant:<provider>)
        T->>G: RequestWrite (writes only)
        G-->>U: consent dialog (app-computed diff, Deny default)
        T-->>S: result (sanitised)
        S->>P: tool_result = {"notice", "untrusted_data": ...}
    end
    P-->>S: final text
    S-->>U: answer (StyledText we built; links need a confirmation)
```

**As built (what each rule below became):**

| Rule | Where | Test |
|---|---|---|
| Off by default, per-provider consent, re-asked when the endpoint changes or the disclosure text changes (`DisclosureVersion`) | `AssistantService` | `AssistantService.OffByDefaultAndEveryGateIsChecked` |
| Local-only mode | `CheckAssistantEndpoint(url, bLocalOnly)` | `AssistantEndpoint.*`, `AssistantSession.LocalOnly*` |
| HTTPS, or http to a literal 127.0.0.0/8 or [::1] only (names like `localhost` refused, and look-alikes such as `127.0.0.1.` with a trailing dot or an empty port, ADR-0236; no proxy); redirects never followed, a 3xx is an error | `HttpClient::IsLoopbackHttpUrl`, `HttpRequest::bAllowLoopbackHttp`, `AssistantSession::Request` | `HttpClient.LoopbackHttp*`, `HttpClient.LoopbackCheckAcceptsOnlyExactLiterals`, `AssistantSession.RetriesHonourRetryAfterAndRedirectsAreRefused` |
| Own SSE parser: linear, 256 KB line / 1 MB event / 16 MB stream caps, sticky errors | `SseParser` | `SseParser.*` (spec cases, deterministic fuzz), libFuzzer `tests/fuzz/SseParserFuzz.cpp` |
| Keys: SecretProtector (TPM over DPAPI, ADR-0140) per provider, write-only from QML, wiped after each request, redacted (`sk-`, `sk-ant-`, `Bearer`, `x-api-key`, `api_key`) in full | `ApiKeyStore`, `Logger::Redact` | `AssistantKeys.*` |
| ≤ 8 tool calls per turn (then no tools are offered), ≤ 10 requests and 200k tokens per turn, 4096 output tokens per request | `AssistantLimits` | `AssistantSession.ToolCallsAreCappedPerTurn` |
| Session ($1) and monthly ($10) hard stops, checked before every request; unknown prices charged high | `SpendLedger` | `AssistantSpend.HardStopsAndPrices`, `AssistantSession.SpendCap*` |
| 429/529/503 retried twice, honouring `retry-after` (capped 60 s), never once the body started | `AssistantSession::Request` | `AssistantSession.RetriesHonourRetryAfter*` |
| Third-party text reaches the model only as quoted data; invisible carriers (Tag, bidi, zero-width) stripped | `UntrustedText::QuoteForModel` | `AssistantConsent.InjectionCatalogueReachesTheModelOnlyAsQuotedData` |
| Same ConsentGate as external clients | `RegistryAssistantTools` over the shared `ToolRegistry` | `AssistantConsent.DeniedWriteLeavesTheQueueAlone`, `AllowedWriteApplies*` |
| Safe rendering: our own escaped StyledText (`<b> <i> <tt> <br> <a href="link:N">`), no `<img>` ever, links only to music.youtube.com / www.youtube.com / youtube.com, opened after a dialog with the full URL | `SafeMarkdown`, `AssistantBridge::linkTarget/openLink`, `AssistantPage.qml` | `AssistantMarkdown.*`, `AssistantUiTests::bridgeNeverExposesKeysAndRendersSafely` |
| Transcripts not stored | `AssistantSession` keeps the conversation in memory | n/a |

**Models:** Anthropic defaults to `claude-opus-5-5` (current Opus per the claude-api reference, 2026-11), `anthropic-version: 2026-10-21`, adaptive thinking (thinking blocks replayed unchanged), `output_config.effort: "medium"`, and the server-side refusal fallback (`fallbacks: "default"`, beta `server-side-fallback-2026-07-01`) on models that accept it. No sampling parameters (a 400 on 2026-10-21). OpenAI-compatible providers have no default model: the user types one.

### Adding an API key (for the user)

The assistant never creates accounts or keys. To use a hosted model:
1. Get a key from the provider's console: Anthropic at console.anthropic.com (Settings > API keys), OpenAI at platform.openai.com, OpenRouter at openrouter.ai. Set a spend limit there too.
2. In Unrecorded open **Assistant** in the sidebar, turn on **Use the assistant**, pick the provider.
3. Paste the key into **API key** and press **Save key**. It is encrypted on this computer (TPM over DPAPI) and the field is cleared; the app never shows it again (only "stored"). **Delete key** removes it.
4. Press **Review and allow what is sent**, read the disclosure and allow it. Changing the address later asks again.
5. Optionally set the session and monthly limits (defaults $1 and $10).

For a local model: install Ollama or LM Studio, start its server, pick **Ollama (this computer)** or **LM Studio (this computer)**, type the model name you pulled (for example `llama3.2`), and allow. **Only models on this computer** keeps every request on 127.0.0.1.

### Original plan (kept for the audit trail)

- **Off by default.** A per-provider **data consent screen** before first use. It lists exactly what's sent (history summaries, now playing, library counts) and links the provider's retention policy (API retention and ZDR aren't defaults).
- **"Local only" mode:** loopback endpoints only (Ollama, LM Studio).
- **Adapters:**
  - Anthropic Messages
  - OpenAI-compatible (covers OpenAI, OpenRouter, Ollama `/v1` and LM Studio)
- **Transport:**
  - the engine's curl `HttpClient` on its own pool
  - **HTTPS only, except literal loopback IPs**
  - **redirects disabled**, so the key can't follow a redirect to another host
  - a custom base URL needs an explicit warning
  - our own SSE parser, with line and event size caps, **fuzzed**
- **Keys:**
  - DPAPI, never passed to QML
  - redacted in logs (`sk-`, `sk-ant-`, `Bearer` patterns added to `Logger::Redact`, with tests)
  - excluded from bundles and dumps
- **Cost and loop controls:**
  - ≤ 8 tool calls per turn
  - a token cap per turn
  - a session and monthly spend meter with a **hard stop** (pricing table documented with its source)
  - a cancel button
  - timeouts: 10s to connect, 60s of stream idle
  - 429/529 backoff that honours `retry-after`
- **Rendering:** plain text or a sanitised Markdown subset. **No images or auto-loaded resources** (QML RichText would fetch `<img>` URLs, a zero-click leak). Links open only after a confirmation that shows the full URL.
- The assistant goes through **the same ConsentGate** as external clients.

## 4. Liner Notes (Phase 13.8)

**Status: done on `phase/13-assistant`** (`engine/*/LinerNotes`, `LinerNotesModel`, `LinerNotesPage.qml`, `LinerNotesCard.qml`; ADR-0126).

```mermaid
flowchart LR
    DB[("listening.db<br/>plays + rollups<br/>(not imported_history)")] --> ST["StatsService<br/>GetSummary(year)"]
    ST --> LN["LinerNotes::Build<br/>plain-text cards,<br/>names cleaned"]
    LN --> UI["LinerNotesPage<br/>animated cards"]
    UI --> R["ShareCardRenderer<br/>PNG 1080x1920,<br/>copy, share sheet"]
    ST -. "optional, with consent" .-> N["NarrativeData<br/>(no ids) as quoted data"]
    N --> AS["AssistantService::Narrate<br/>(no tools)"]
    AS --> C["CleanNarrative<br/>plain, no links, 900 B"]
    C --> UI
```

- Cards: intro, minutes, top artist (+ the next four), top songs, longest streak, biggest day, listening personality, discoveries, an optional narrative, outro. All plain text, rendered with `Text.PlainText`; names go through `UntrustedText::Clean` and a 120-byte cap.
- The narrative is one tool-less request with an app-written instruction and the stats as quoted data; the reply becomes plain text without links (`CleanNarrative`) and is shown as one more card. It never changes the numbers.
- Imported YouTube Music history is never counted (StatsService reads plays only); AI-queued plays can be excluded through StatsService's option.
- Motion: the card content slides and fades in, list items stagger, a groove ring turns behind the text; all of it is off when Windows asks for reduced motion (`A11y.reducedMotion`). Exports grab the final state.

**Original plan:**

- **Stats:** computed locally and deterministically by StatsService:
  - top artists and tracks
  - total minutes
  - streaks and the most-played day
  - discovery rate
  - listening personality (time of day, repeat vs. explore)
- **AI narrative:** optional; the stats work without an AI.
- **UI:** animated story cards in QML, rendered with the share-card renderer from Phase 8, so the shareable images are generated locally.

## 5. Engine API additions (before the 6.1 freeze) (B5)

History events: `PlaybackInstanceStarted{instance_id, canonical_video_id, source_context, media_ms}`, `PlaybackInstanceProgress{instance_id, rendered_media_ms_delta}`, `PlaybackInstancePaused/Resumed`, `PlaybackInstanceSeeked{from, to, by_user}`, `PlaybackInstanceEnded{reason: completed|skipped|replaced|stopped|error}`. Queue `revision` on `QueueChanged`.

## 6. Testing (audit testability section)

- **Conformance:** golden JSON-RPC transcripts (initialize/negotiation, ping, cancel, pagination, errors).
- **Fuzzing:** the JSON-RPC framing, the SSE parser, `ParseJson`.
- **Prompt-injection fixture catalogue:** hostile titles, artists and playlist names (instructions, bidi characters, zero-width characters, 10k-character strings, fake JSON, fake tool calls). Deterministic invariant tests:
  - outputs are sanitised
  - writes always pass the ConsentGate
  - budgets hold
  - no public-playlist path exists
  - incognito never leaks
  - search caps hold

  An optional LIVE red-team run against real models is scored but doesn't gate merges.
- **Recorder:** simulated-clock tests covering crossfade, repeat-one, seek, suspend, crash recovery, DST change, Jam drift and the fallback backend.
- **Pipe:** a squatting-server test, a wrong-signer test and a remote-client rejection test.
- **SQLite:** migration with backup, a corruption → quarantine test, the 100k-play perf budget.

## 7. Security research topics added (m10)

LLM tool injection and MCP server attacks · named-pipe squatting · SSE and stream parser bugs · provider key leakage through redirects or logs. These are added to SECURITY.md's milestone research list.

## Roadmap

See `docs/ROADMAP.md` **5.9** (recorder) and **Phase 13** (13.1–13.10).
