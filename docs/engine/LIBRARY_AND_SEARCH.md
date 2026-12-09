# Library and search

> **When to read this:** touching library sync, `metadata.json`, the LibraryCacheManager, or the local search engine.

**Status:** Core implemented on `phase/05-library` (see ROADMAP Phase 5 for what remains). As-built details: ADR-0015 (cache format), `engine/Public/{Library,Cache,Queue,History}`. Automatic sync (sign-in, account switch, first start, focus, and the library following every mutation): `feat/auto-sync`, ADR-0170 to ADR-0172.

## Sync triggers

```mermaid
flowchart LR
    subgraph FULL["Full sync (incremental, 5.2.3)"]
        direction TB
        SI["Sign-in finished<br/>(login window)"]
        SW["Account or brand switch<br/>(or stale-identity fallback)"]
        FS["Start: session,<br/>no library cache"]
        ST["Start: cache older<br/>than the interval"]
        PE["Periodic<br/>(library.sync_interval_minutes, default 60)"]
        FO["Window active again<br/>after 5+ min away,<br/>5+ min since the last sync<br/>(2 s debounce)"]
        F5["F5 · Sync button · Settings"]
    end
    subgraph MUT["Mutation succeeded"]
        direction TB
        ED["EditPlaylist<br/>add · remove · move · rename"]
        CR["CreatePlaylist · DeletePlaylist"]
        LK["RateTrack like / unlike"]
        AL["RatePlaylist<br/>album save / remove"]
        SU["SetSubscribed"]
    end
    FULL --> SCH["LibrarySyncScheduler<br/>one worker · one job at a time<br/>coalesces full syncs"]
    MUT -->|"local edit first<br/>(restored if refused)"| LCM["LibraryCacheManager::Update<br/>LibraryUpdated at once"]
    MUT -->|"target: playlist · list ·<br/>liked · albums · subscriptions"| DEB["debounce 3 s after the last edit<br/>(15 s max)"]
    DEB --> SCH
    SCH -->|"RunOnce"| SS["SyncService"]
    SCH -->|"RefreshTarget<br/>(only that part)"| SS
    SS -->|"every request"| RL["InnerTube RateLimiter"]
    SS --> LCM
    LCM --> UI["Library page, sidebar,<br/>playlist pages follow"]
```

Interval 0 ("manual") turns off the periodic, stale-startup and focus syncs; sign-in, account switch and a missing library still sync, because without them there is no library at all. Nothing runs without a session. The full sync's progress shows in the sidebar and the library header (`docs/ui/QT_UI.md`, "Library sync indicator"); targeted refreshes are silent and only publish `LibraryUpdated`.

## Sync and warm start

```mermaid
sequenceDiagram
    autonumber
    participant APP as App start
    participant LCM as LibraryCacheManager
    participant SS as SyncService
    participant IT as InnerTube
    participant FS as metadata.json
    participant SE as SearchEngine
    participant BUS as EventBus
    APP->>LCM: load
    LCM->>FS: read last metadata.json
    LCM-->>APP: library ready in ms, warm start
    LCM->>SE: build index
    APP->>SS: LibrarySyncScheduler: sign-in, switch, first start, startup, periodic, focus or F5
    SS->>IT: liked songs, playlists, albums, artists, subscriptions
    Note over SS,IT: incremental: re-fetch a playlist only if count or last-modified changed
    SS->>FS: write + validate against schema
    SS-->>BUS: progress events
    SS->>LCM: ReloadAsync
    LCM->>LCM: checksum diff
    alt changed
        LCM->>LCM: pending-update swap
        LCM->>SE: rebuild index
        LCM-->>BUS: library-updated
    end
```

## Search scoring

```mermaid
flowchart LR
    Q["query"] --> N["normalise<br/>Unicode case-fold,<br/>strip diacritics"]
    N --> T["tokenise<br/>stop words, CamelCase split"]
    T --> IDX["inverted index lookup"]
    IDX -- hit --> SC["score<br/>title 3, artist 2, album 1<br/>prefix bonus 1.5"]
    IDX -- miss --> LV["Levenshtein<br/>threshold min 2, len/3"]
    LV --> SC
    SC --> R["ranked results"]
```

## Design decisions

- **`metadata.json`** follows doc Â§3.6 and is validated against `resources/metadata_schema.json` on every write.
- **LibraryCacheManager** follows doc Â§4.3 exactly: warm start in milliseconds, `ReloadAsync`, checksum diff, `library-updated` event, pending-update swap.
- **Checksum and locking (ADR-0235):** the checksum is of the snapshot's JSON with `fetched_at` set to 0, computed the same way on the warm start and on every publish (the warm start used to hash the file's text, fetched time included, so the first sync of every session rewrote the file and re-rendered the library). `GetLibrary` (the GUI thread) only takes the snapshot mutex, which is never held across the disk write; writers, `Rebind` and `LoadFromDisk` are serialised by a separate writer mutex held across it, so an account switch waits for a write in progress and nothing lands in the previous account's file afterwards.
- **SearchEngine** follows doc Â§4.2: inverted index; weights title 3, artist 2, album 1; prefix bonus 1.5; Levenshtein with threshold `min(2, len/3)` only on misses; stop words; CamelCase split.
- **Deviation from the doc:** Unicode case-folding and diacritic stripping replace the doc's ASCII-only rule, because global libraries need it.
- Two entry points: `SearchInScope` (e.g. in-playlist search) and `SearchLibraryWide`.
- Sync runs on a background thread through the global RateLimiter, with no parallel bursts.
- Incremental reuse also needs the old copy to be whole: a copy holding fewer tracks than its listed count (more than 2% or 2 tracks short) is re-fetched. Copies synced before 2026-11-26 stopped at 100 tracks (the continuation token had moved, see INNERTUBE.md) while carrying the right count, so "count unchanged" kept them short forever.
- The playlist page shows a synced copy instantly and refreshes it with one request (ADR-0037); a short copy is shown and then loaded in full.

## Automatic sync and mutation consistency (ADR-0170 to ADR-0172)

**Why it used to be manual.** Nothing in the engine ever started a sync. `Engine::SyncLibrary` only ran when called, and the only callers were F5, the library page's button and a `QTimer` in `SettingsBridge` that first fired a full interval (60 min) after the app started. Sign-in (`Engine::SignIn`), the account switch (`SwitchIdentity`) and the startup task did not ask for one, so a fresh sign-in showed "Sync your library (F5)" until the user pressed it. Mutations (`EditPlaylist`, `CreatePlaylist`, `DeletePlaylist`, `RateTrack`, `SetSubscribed`) only sent the request: the library snapshot kept the old track counts, the old playlist list and the old liked songs until the next full sync.

**`LibrarySyncScheduler`** (`engine/Public/Library/LibrarySyncScheduler.h`) owns one worker thread, and every sync job runs on it, one after another:

| Job | When | Cost |
|---|---|---|
| Full sync (`SyncService::RunOnce`) | `SyncTrigger`: SignIn, AccountSwitch, FirstStart, Startup, Periodic, FocusRegained, Manual | Incremental: liked songs one request when nothing deep changed (head splice, ADR-0172), the playlist list, only playlists whose title or count changed, albums, artists, subscriptions |
| Targeted refresh (`SyncService::RefreshTarget`) | 3 s after the last successful mutation of a target (at most 15 s after the first) | One request when the server agrees (first batch matches), the whole playlist only when it doesn't |

- **Coalescing.** At most one full sync waits. A manual request while one runs is answered by the running one. A sign-in or account switch while one runs queues one more, since the running one belongs to the old session or identity (its publish is refused by the library epoch anyway). A full sync that starts after an edit drops that edit's pending refresh: it fetches the newer data itself.
- **Focus.** `Engine::SetAppActive(false/true)` from the app's `applicationStateChanged`. Coming back after at least 5 minutes in the background, with at least 5 minutes since the last sync, queues a FocusRegained sync 2 s later (an alt-tab straight back out adds nothing).
- **Periodic.** Counted from the end of the last full sync (`library.sync_interval_minutes`, 15 min to a day, default 60; 0 = manual). The engine owns the timer now (`EngineOptions::LibrarySyncIntervalMinutes`, `Engine::SetLibrarySyncInterval`), so it runs whether or not the Settings page was ever opened, and it starts counting from the sign-in sync.
- **Account safety.** One worker means no two syncs ever overlap, and every request inside goes through InnerTube's RateLimiter. Targets are debounced, focus and periodic are gapped, and nothing runs signed out. `LibrarySyncScheduler.TheWorkerRunsEveryJobOneAtATime` checks that four threads asking at once never put two requests in flight.

**Mutations (`LibraryEdits`).** Each mutation edits the local snapshot before it is sent (`LibraryCacheManager::Update`, atomic read-modify-publish), so `LibraryUpdated` reaches the library page, the sidebar counts and the add-to-playlist menu in the same frame as the optimistic UI (ADR-0039). If the request fails, the touched part is restored from the snapshot taken before. If it succeeds, the target is queued for a refresh, and the local copy then follows the server.

| Mutation | Local edit | Refresh target |
|---|---|---|
| `EditPlaylist` add | Appended if the track's metadata is known (library or queue), count +1; else nothing is invented | `Playlist` (the added row has no entry id yet, so the refresh fetches the real list) |
| `EditPlaylist` remove, move, rename, privacy | By entry id (`SetVideoId`); count -1 for a remove | `Playlist` (one request when the first batch matches) |
| `CreatePlaylist` | Added after liked songs once the id is known, with the known tracks | `PlaylistList` + `Playlist` |
| `DeletePlaylist` | Removed | `PlaylistList` |
| `RateTrack` | Like: top of liked songs (metadata known); unlike or dislike: out of liked songs; every copy carries the rating | `Liked` (head splice: usually one request) |
| `RatePlaylist` (v8) album | Remove: the album card goes; save: nothing local (no card) | `Albums` |
| `RatePlaylist` other playlist | Remove: a saved (not owned) playlist goes | `PlaylistList` |
| `SetSubscribed` | Unsubscribe: the artist goes from Subscriptions; subscribe: nothing local | `Subscriptions` |

"Library artists" in the request means the subscribed artists (`FEmusic_library_corpus_artists`, the Subscriptions tab). The Artists tab (`FEmusic_library_corpus_track_artists`) lists the artists of library songs, which subscribing doesn't change, so it isn't refreshed.

**The playlist page follows too.** `CollectionStore` compares each library update with the previous snapshot and takes over a playlist's new library copy for an open entry when that playlist changed in the library (a mutation from another page, a refresh where the server disagreed, a sync), the copy is whole and the entry isn't loading (`docs/ui/QT_UI.md`).

**Cookie import** (`ytm-cli login-import`) runs in another process; the app sees the session at its next start, and with no library cache for it that start is a FirstStart sync.

**Tests:** `LibraryAutoSyncTests.cpp` (engine): `LibraryEdits.*` (local state after every mutation and restore), `LibraryRefresh.*` (the server wins; an unchanged playlist and a liked list changed at the top cost one request; the list adds, drops and recounts), `LibraryScheduler.*` (first start, stale startup, manual interval, sign-in during a sync, coalescing, account switch, debounce, max wait, full sync covering edits, focus, periodic, one job at a time); `EngineApi.SignedOutTheAutomaticTriggersStayQuietAndManualSyncExplains`.

### Library pages render from the snapshot and follow it as a diff (ADR-0180, 2026-11-28)

The library page, the sidebar and every synced playlist render from the snapshot in memory (warm-started from `metadata<suffix>.json`), never from the network. A sync, a mutation's local edit or a targeted refresh publishes `LibraryUpdated`; `LibraryModel` applies it with `ApplyKeyedRows` (rows keyed by what they open), and an open playlist page takes a changed library copy through `CollectionStore::FollowLibrary` as a keyed diff of its rows (`setVideoId`, else video id). Rows that appear fade in, rows that go fade out, the rest slide: nothing resets while the user looks at it. Section, sort and filter changes still rebuild at once. See `docs/ui/QT_UI.md` "Cached pages and animated refreshes".

## Tasks (from the plan)

- [ ] 5.2.1 Background library sync (liked, playlists with all tracks, albums, artists, subscriptions)
- [ ] 5.2.2 Write and validate `metadata.json`
- [ ] 5.2.3 Incremental playlist refresh
- [ ] 5.2.4 Startup, periodic (configurable) and manual F5 triggers
- [ ] 5.2.5 Progress events
- [ ] 5.3 LibraryCacheManager per doc Â§4.3
- [ ] 5.4.1–5.4.3 SearchEngine, scoped and library-wide, Unicode folding
- [ ] 5.4.4 Benchmark: 50k tracks under 5ms per query

## Benchmark results

| Date | Tracks | p50 query | p95 query | Commit |
|---|---|---|---|---|
| | | | | |

## Open questions / to fill in during implementation

- How to detect "last-modified" for a playlist (does InnerTube expose it, or do we hash the first page?). Partly answered: targeted refreshes and liked songs compare the first batch (ADR-0172); a full sync still goes by title and count.
- Default periodic sync interval: 60 minutes, counted from the last sync (ADR-0170).
- Stop-word list (language coverage).
- Whether JSON indices outgrow themselves and sqlite3 is needed.
