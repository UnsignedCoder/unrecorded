# Library and search

> **When to read this:** touching library sync, `metadata.json`, the LibraryCacheManager, or the local search engine.

**Status:** Core implemented on `phase/05-library` (see ROADMAP Phase 5 for what remains). As-built details: ADR-0015 (cache format), `engine/Public/{Library,Cache,Queue,History}`.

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
    APP->>SS: trigger: startup, periodic or F5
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
- **SearchEngine** follows doc Â§4.2: inverted index; weights title 3, artist 2, album 1; prefix bonus 1.5; Levenshtein with threshold `min(2, len/3)` only on misses; stop words; CamelCase split.
- **Deviation from the doc:** Unicode case-folding and diacritic stripping replace the doc's ASCII-only rule, because global libraries need it.
- Two entry points: `SearchInScope` (e.g. in-playlist search) and `SearchLibraryWide`.
- Sync runs on a background thread through the global RateLimiter, with no parallel bursts.
- Incremental reuse also needs the old copy to be whole: a copy holding fewer tracks than its listed count (more than 2% or 2 tracks short) is re-fetched. Copies synced before 2026-11-26 stopped at 100 tracks (the continuation token had moved, see INNERTUBE.md) while carrying the right count, so "count unchanged" kept them short forever.
- The playlist page shows a synced copy instantly and refreshes it with one request (ADR-0037); a short copy is shown and then loaded in full.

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

- How to detect "last-modified" for a playlist (does InnerTube expose it, or do we hash the first page?).
- Default periodic sync interval.
- Stop-word list (language coverage).
- Whether JSON indices outgrow themselves and sqlite3 is needed.
