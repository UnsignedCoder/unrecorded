# Migration from Spotify and two-way sync

> **When to read this:** before touching `engine/*/Migration`, `app/*/Bridge/MigrationBridge.*`, `app/qml/pages/MigratePage.qml`, or anything that writes to the user's library on someone else's behalf. Decisions: ADR-0191 to ADR-0195. Security: `docs/SECURITY.md` "Migration and sync".

```mermaid
flowchart LR
    subgraph Source["Spotify (read)"]
        API["Web API<br/>(user's own app, PKCE)"]
        EXP["Download your data<br/>YourLibrary.json, Playlist*.json"]
    end
    API --> LIB[SourceLibrary]
    EXP --> LIB
    LIB --> JOB["MigrationJob<br/>(job.json, resumable)"]
    JOB -->|"one paced search per song"| MATCH["TrackMatcher<br/>+ MatchCache"]
    MATCH -->|Matched| WRITE["Likes, playlists,<br/>albums, subscriptions"]
    MATCH -->|"Uncertain / NotFound"| REVIEW["Review list<br/>(the user picks)"]
    REVIEW --> WRITE
    WRITE --> YTM[(YouTube Music<br/>through Engine commands)]
    YTM <-->|"opt-in, in the app only"| SYNC["Two-way sync<br/>SyncPlanner + guard"]
    API <--> SYNC
```

![The sync loop](../diagrams/migration-sync.svg)

## What it does

- **Migrate, no cap.** Liked Songs become YouTube Music likes, playlists become new private playlists (description gets "Imported from Spotify by Unrecorded"), saved albums go to the library, followed artists become subscriptions. Each part is optional. There is no song limit and nothing to pay; the only limit is pace: one YouTube Music search per song, about 1,000 calls an hour, so a 5,000-song library takes a few hours in the background.
- **Two sources.**
  - The **Spotify Web API** through the user's own Spotify developer app (client id in `migration.spotify_client_id`). Read and write, so it also powers sync.
  - The **"Download your data" export** (Account data ZIP). Read only, no app, no API; Spotify takes up to a few days to send it.
- **Review.** Songs the matcher isn't sure about (Uncertain) or can't find (NotFound) wait for the user: pick a candidate, search with their own words, or skip. Nothing uncertain is ever written automatically.
- **Two-way sync** (off by default, never turned on by itself). Linked pairs (Liked Songs ↔ Liked Songs, chosen playlist ↔ playlist). While the app runs (window or tray) it polls every 15 minutes (5 to 1,440), diffs each side against the last baseline and applies the difference to the other side. It never runs on the Jam server or anywhere else: that would need both accounts' credentials on a machine we don't control.

## Engine pieces (`engine/Public/Migration`)

| File | What |
|---|---|
| `Pkce.h` | RFC 7636 helpers: CNG `BCryptGenRandom` verifier (64 chars) and `state` (43 chars), S256 challenge via `Hash::Sha256`, constant-time compare, form encoding |
| `OAuthLoopback.h` (+ `Private/Platform/Win/OAuthLoopback.cpp`) | One-shot listener on `127.0.0.1:<port>/callback`: `SO_EXCLUSIVEADDRUSE`, single use, 3-minute timeout, 5 s (wall clock) / 8 KB per request, state checked in constant time, forged callbacks refused without ending the wait, fixed answer pages with `default-src 'none'` |
| `SpotifyClient.h` | Token exchange and refresh (no client secret), pagination that follows `next` only on the API host, refresh-once on 401, 429 (and 502/503, except for a POST such as adding playlist items, which could land twice; ADR-0236) with `Retry-After` (waited out up to 120 s, honouring the stop token, 3 retries; `QUOTA_EXCEEDED` or longer becomes `RateLimited`), own limiter (burst 4, 2/s) |
| `SpotifyExport.h` | Reads `YourLibrary.json` and `Playlist*.json` from a folder (not recursive) or picked files: 64 files, 64 MB each, `ParseJson` depth and size limits, every field type-checked and truncated |
| `TrackMatcher.h` | Normalisation and scoring (table below), verdicts |
| `MatchCache.h` | `migration/matches.json`: Spotify key → verdict, video id → Spotify id; user decisions are never overwritten |
| `MigrationJob.h` | The state machine; `Next()` is pure over the job and the cache |
| `SyncPlanner.h` | Pure two-way and source-of-truth planning, the guard, undo |
| `YtmTarget.h` | Everything the feature does to YouTube Music, as an interface (the Engine implements it; tests fake it) |
| `MigrationService.h` | Owns the above, one worker thread, files in `<DataDir>/migration/` |

Files in `<DataDir>/migration/`: `spotify.json` (client id, Spotify user id and display name; no secret), `spotify.key` (the refresh token, sealed by `ApiKeyStore`: TPM over DPAPI like `cookies.bin`), `matches.json`, `job.json`, `sync.json`, `snapshots/` (both sides before each destructive sync, last 10 per pair).

### Every request is paced

```mermaid
sequenceDiagram
    participant W as Migration worker
    participant B as Slow bucket (1 per 2.5 s + jitter)
    participant R as Account RateLimiter
    participant Y as YouTube Music
    W->>B: Acquire
    B-->>W: slot
    W->>R: MusicApi.Search(query, songs chip)
    R->>Y: POST /search
    Y-->>W: results
    W->>W: TrackMatcher.Classify → MatchCache
```

YouTube Music calls go through `MusicApi` (the account `RateLimiter`, rule 6) and, on top, the migration's own bucket (`PaceCapacity` 1, `PaceRefillPerSecond` 0.4, `PaceJitter` 1.5 s). Writes go through the Engine's own mutation commands (`RateTrack`, `CreatePlaylist`, `EditPlaylist`, `RatePlaylist`, `SetSubscribed`), so the synced library follows each edit. Five transient errors in a row pause the job ("YouTube Music kept refusing requests"); a sign-in problem pauses it with a message; switching YouTube Music accounts pauses it before any write to the other account.

The songs filter is the chip YouTube Music offers on the first unfiltered search (its params are learned, never hardcoded); in another UI language without that chip the unfiltered results are used.

### The matcher

| Signal | Weight | How |
|---|---|---|
| Title | 0.45 | normalised: exact 1.0, else token overlap blended with edit distance; one inside the other at least 0.8 |
| Artist | 0.30 | primary artist found 0.6 + share of all credits 0.4; unknown 0.5 |
| Duration | 0.15 | within 3 s 1.0, 8 s 0.7, 20 s 0.3, else 0; unknown (the export) 0.5 |
| Album | 0.05 | equal or containing |
| Explicit | 0.05 | equal 1.0, differ 0; unknown 0.5 |

Normalisation folds case and diacritics (the library `SearchEngine::Normalise`), drops "feat./ft./featuring" credits, bracketed and " - " suffixes ("2011 Remaster", "Deluxe Edition"), apostrophes (straight and curly), and collapses punctuation; "&" reads "and"; "The " is dropped from artists. **Version tags** (live, remix, acoustic, instrumental, karaoke, demo, cover, slowed, sped up, a cappella, reprise, orchestral) must agree, or the score loses 0.25: "Yellow (Live)" never matches "Yellow" with confidence.

Verdict: Matched at 0.80 or more with a 0.04 lead over the runner-up (or the runner-up is the same title and artist, e.g. a clean and an explicit upload); Uncertain from 0.50; NotFound below (candidates are kept, so the user can still pick one).

### The job

```mermaid
stateDiagram-v2
    [*] --> Matching: StartMigration
    Matching --> Writing: every song has a verdict
    Writing --> Review: some songs Uncertain/NotFound
    Writing --> Done
    Review --> Writing: ApplyReview
    Matching --> Matching: Pause / Resume (survives restart, comes back paused)
    Writing --> Writing: Pause / Resume
    Matching --> Cancelled: Cancel
    Writing --> Cancelled: Cancel
```

Only a job in Matching or Writing runs: a run that was queued behind other worker work (a source load, a sync pass, a review search) and finds the job cancelled or finished by the time it starts does nothing, and the runner re-checks the phase and its stop token under the lock before every step. Before ADR-0235 such a run turned "nothing to do" into Done and saved a cancelled migration as finished.

A song in Liked Songs and three playlists is searched once. Writes are recorded per destination, and before writing the job checks what is already there (liked songs from the synced library, the playlist's current entries), so a re-run or a resumed job never duplicates. A lost `job.json` still finds the playlists it made by title and marker. `job.json` and `matches.json` are written at most every 5 s (atomic), and at once whenever a playlist is created.

## Two-way sync

```mermaid
flowchart TD
    A[Poll: read both sides] --> B{Baseline?}
    B -->|"setup: source of truth"| S["PlanFromSource:<br/>other side made to match"]
    B -->|"setup: keep both"| M["PlanTwoWay with empty baseline:<br/>union, no removals"]
    B -->|running| T["PlanTwoWay:<br/>diff each side vs baseline"]
    S & M --> P["Preview (nothing written)"] -->|"user confirms"| X
    T --> G{"Guard: > 25 removals,<br/>> 10% of the pair,<br/>or one side empty"}
    G -->|tripped| H["Pair waits: Apply / Don't"]
    G -->|ok| X["Snapshot both sides<br/>if anything is removed"] --> Y[Apply: adds first, then removals] --> Z[New baseline, Undo available]
```

- **Baseline** = links (Spotify id, video id) of songs on both sides after the last sync. A linked song gone from one side is removed from the other; gone from both, the link drops. A new song is looked up on the other side (match cache, then one paced search; the reverse direction searches Spotify with the same matcher) and added; if it's already there it is just linked; if not found it's listed as unmatched and nothing happens.
- **Conflicts:** add wins over remove (removed on one side, re-added on the other: kept on both); added on both: linked once; removed on both: link dropped; an unmatched song never causes a removal.
- **Setup without a migration:** the user picks the source of truth (Spotify or YouTube Music) or "Keep both". The preview shows the exact adds and removes; the page requires an extra "I understand N songs will be removed" before Confirm. Confirm re-plans and refuses if either side changed since the preview. Only then does sync turn on.
- **Only whole reads, only the same accounts (ADR-0227):** if either side was read only in part (Spotify's 20,000-song bound or page limit, a `next` link off the API host, a YouTube Music page that failed), the pair shows an error and nothing is written; the next poll tries again. The sync remembers the YouTube Music account and the Spotify user it was set up with and pauses on any other; a held plan and Undo check both too.
- **Guard:** a plan with more than 25 removals, more than 10% of a pair of at least 20 songs, or any removal while one side reads as empty, waits as `needs_confirmation`. Declining pauses the pair.
- **Snapshots and Undo:** before a plan that removes anything, both sides and the plan are saved in `snapshots/`. Undo applies the inverse of the last applied changes.
- **Dry run:** "Preview" computes every pair's plan and shows it without applying.
- Spotify's Liked Songs are re-read only when the first page (total and newest 50 ids) changed; playlists only when `snapshot_id` changed. YouTube Music's side comes from the synced library after a (coalesced) library refresh. The refresh honours the worker's stop token, and a cancelled refresh ends the pass before anything is compared (ADR-0234).

## The user's steps

### Spotify app (for "Connect Spotify")

The page walks through this (MigratePage "Connect Spotify" guide):

1. Open <https://developer.spotify.com/dashboard>, log in, accept the developer terms (the user does this; we never accept terms for them).
2. **Create app**: App name and App description are free text; Website can stay empty.
3. **Redirect URIs**: add `http://127.0.0.1:43821/callback` exactly (the port is `migration.spotify_port`, 1024 to 65535). Spotify refuses `localhost`; loopback literals over plain http are allowed.
4. Tick **Web API**, accept the Developer Terms of Service, **Save**.
5. Open the app's **Settings**, copy the **Client ID** (not the secret).
6. Paste it on the page: "Save and test the connection" signs in through the browser.

Development mode (February 2026 rules, ADR-0191): the app owner needs Spotify Premium, and only the owner and up to five allowlisted users can use the app, which is why each person makes their own.

### Data export (no app)

1. Spotify account → Privacy (<https://www.spotify.com/account/privacy/>) → "Download your data" → tick **Account data** → **Request data**, confirm the email.
2. Wait for the second email (Spotify says up to 5 days), download and extract the ZIP.
3. "Choose folder…" and pick the extracted folder (it holds `YourLibrary.json` and `Playlist1.json`, …).

## Engine API (v17)

`Engine::Migration()` returns the `MigrationService`; `Events::MigrationChanged{MigrationSnapshot}` fires on every change (about 3 per second at most during a job). The snapshot carries no token, code or verifier. See `docs/ENGINE_API.md` "v17".

## UI

`MigrationBridge` (QML singleton `Migration`) mirrors the snapshot as `state`, the review list as `reviewItems`, and the user's own YouTube Music playlists as `ytmPlaylists`; `MigratePage.qml` (route `migrate`, from Settings > General and the Library header). `ExternalUrlGuard` allows exactly `https://accounts.spotify.com/authorize`, `https://developer.spotify.com/dashboard` and `https://www.spotify.com/account/privacy/`. Tests: `tst_migrate.qml` (stand-in service, every state, screenshots with `YTM_SHOTS_DIR`).

## Tests

`tests/engine/Migration/`: `PkceLoopbackTests.cpp` (RFC 7636 vector, loopback: code once, wrong state, strays, decline, timeout, stop, taken port), `SpotifyTests.cpp` (PKCE exchange, pagination, 401 refresh, off-host `next`, 429 and quota, owned-only playlist items, the 2026 write endpoints, parsing; a real `HttpClient` against a loopback fake for PUT/DELETE; the export), `MatcherPlannerTests.cpp` (tricky titles, cache, job state machine and file, planner rules, guard, inverse), `MigrationServiceTests.cpp` (export to YouTube Music with review, 1,500 songs, resume after restart, account switch, PKCE sign-in with a sealed token, sync off by default, source-of-truth preview, merge, guard, dry run, undo). Fakes only: `FakeYtm` and `FakeSpotify` (`MigrationFakes.h`); nothing touches a real account or `%APPDATA%`.

## Live check (for the user, deliberately)

Not run by the agents. With a throwaway Spotify playlist and a test YouTube Music playlist:
1. Create the Spotify app (steps above), paste the client id, "Save and test the connection".
2. "Read my library", untick everything except one small playlist, Start; watch progress, review, results.
3. Two-way sync: pair the small playlist with the new YouTube Music copy, "Keep both", Preview, Confirm; add a song on each side; "Sync now"; check both; Undo.
