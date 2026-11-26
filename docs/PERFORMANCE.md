# Performance

> **When to read this:** doing performance work, adding something to the startup or playback path, or recording a measurement before a release.

**Status:** Planned (Phase 9)

## Where the budgets apply

```mermaid
flowchart LR
    S["process start"] --> L["LibraryCacheManager<br/>warm start from metadata.json"]
    L --> I["interactive library<br/>budget: under 800ms"]
    I --> P["playing"]
    P --> M["window minimised<br/>budget: under 1% CPU"]
    P --> R["resident memory<br/>budget: under 150MB"]
    PKG["installer"] --> SZ["budget: under 30MB<br/>excluding Qt runtime"]
```

## Budgets

| # | Budget | Target | How to measure |
|---|---|---|---|
| 9.7.1 | Warm start to interactive library | < 800ms | |
| 9.7.2 | RAM while playing | < 150MB | |
| 9.7.3 | CPU while playing, window minimised | < 1% | |
| 9.7.4 | Installer size, excluding Qt runtime | < 30MB | |

Related targets from other phases:

| Area | Target | Source |
|---|---|---|
| Local search | 50k tracks, < 5ms per query | 5.4.4 |
| Seek accuracy | within 20ms | 4.11.2 |
| Gapless boundary | no silence beyond 5ms | 4.11.3 |
| Lyrics highlight | within ±100ms | M8 |
| Jam drift | p95 < 300ms, aim < 50ms | 10.8.2 |
| Jam failover | < 2s | M10 |

## Tools

- ETW / WPA for CPU, memory and startup traces.
- The QML profiler for the UI.
- `tools/drift-meter` for lyrics and Jam timing.

## Measurements

| Date | Commit | Build | Machine | Warm start | RAM playing | CPU minimised | Installer | Notes |
|---|---|---|---|---|---|---|---|---|
| 2026-11-25 | Phase 0 | RelWithDebInfo | dev box (Win 11) | n/a | 66 MB working set / 81 MB private (Hello-Qt window, idle, nothing playing) | n/a | n/a | Baseline: Qt Quick window + engine core only. Every later feature is measured against this. |
| 2026-11-26 | phase/05 | RelWithDebInfo | dev box (Win 11) | n/a | n/a | n/a | n/a | **SearchEngine: 0.29 ms/query over 50k tracks** (budget 5 ms; debug 6.95 ms). First version was 83 ms (debug): per-candidate hash-map vectors replaced by flat score arrays + partial sort |
| 2026-11-26 | phase/08 (lyrics UI) | Debug | dev box (Win 11, 60 Hz) | n/a | n/a | n/a | n/a | **Lyrics view:** `LyricsModel::tick` 1.35 µs per frame; full-screen view while playing 60 fps (mean frame 16.6 ms, max 27 to 35 ms, no frame over 35 ms in 4 s); 66-line document to first frame 154 ms. See "Lyrics view" below |
| 2026-11-26 | phase/07 | Release + Debug | dev box (Win 11, loaded) | n/a | n/a | n/a | n/a | **UI responsiveness:** Play → bar 1296 → 162 ms (release), next 385 → 83 ms; 0 GUI stalls in release before and after. See "UI responsiveness" above |
| 2026-11-26 | phase/13 | Release | dev box (Win 11, loaded) | n/a | n/a | n/a | n/a | **StatsService:** year summary over 100k plays 44 ms (36 ms excluding AI plays), budget 200 ms; first version 657 ms. See "Listening stats" below |

## UI responsiveness (2026-11-26, ADR-0039)

```mermaid
flowchart LR
    W["UiStallWatchdog<br/>(GUI heartbeat 50 ms)"] -- "stall > 250 ms" --> S["stack samples every 250 ms<br/>(RtlVirtualUnwind while suspended)"]
    S --> L["ytm.log: 'UI thread stalled for N ms in: ...'<br/>+ 'UI stall sample n'"]
    D["scripted run: UIA finds items,<br/>posted mouse messages click"] --> T["PrintWindow polling:<br/>ms until the region changes"]
```

**Method.** The real app with the signed-in Premium profile, driven by a script (UI Automation to find items by accessible name, posted `WM_MOUSE*` messages to click, so the user's mouse is untouched). "Click to visible response" is the time until the watched region of the window (player bar or page header) changes, captured with `PrintWindow` in a loop; the capture loop itself takes ~80–100 ms per frame, so that is the floor of these numbers. Stalls come from `UiStallWatchdog` (OutputDebugString capture, because other processes rotated the shared log file during the runs). Dev box under heavy parallel load (other builds and test runs), so absolute numbers are noisy; the before/after pairs ran back to back.

**Click to visible response** (same scripted run each time):

| Action | Debug before | Debug after | Release before | Release after |
|---|---|---|---|---|
| Album "Play" → player bar shows the track | 4112 ms (first track unplayable) / 963 ms | 133 ms | 1296 ms | 162 ms |
| Next → bar shows the next track | 1497 ms | 166 ms | 385 ms | 83 ms |
| 6 × Next 150 ms apart | every skipped track resolved in turn | bar follows each press; only the last track resolves | same as debug | same as debug |
| Play/pause icon | waits behind any load in progress | 83 ms (next frame) | 84 ms | 149 ms |
| Open album / playlist from a card | the old page stays frozen while the new one is built (400–650 ms stalls) | placeholder with the card's header in the first frame (seen at 60 ms) | 100 ms | 109 ms |

**GUI-thread stalls over 250 ms** (excluding startup):

| Run | Stalls | Longest | Where |
|---|---|---|---|
| Debug, original code (navigation part only) | 5 | 653 ms | page construction (Explore, Charts, back to Explore) |
| Debug, engine fix only | 9 | 916 ms | first play (hidden queue drawer and Now Playing building delegates), page construction, `CollectionPageModel::RefreshDownloads` on a 427-track playlist |
| Debug, after | 7 | 639 ms | page construction only (one incubation slice per view inside Qt), 302 ms in `CollectionPageModel::RefreshDownloads`; none on play, next, pause, queue or mini player |
| Release, before | 0 | – | (startup: 1238 ms creating the window) |
| Release, after | 0 | – | (startup: 638 ms) |

**Findings.**
- Release never froze in normal use: the lag was waiting. Every playback action waited for the stream to resolve, and rapid presses queued full resolves. Fixed in `PlaybackController` (pending snapshot on the caller's thread, newest request only).
- The freeze while album tracks were skipping every 2 s (the Media Foundation edit-list bug, 648616b): each track change reset `QueueListModel` and rebuilt the delegates of two hidden queue views, and Now Playing fetched a palette per track. Fixed with a two-row `dataChanged` path and building Now Playing and the drawer on first open.
- The watchdog itself could deadlock: it suspended the GUI thread and then walked the stack with dbghelp, which loads symbols and allocates. If the GUI thread held the heap or loader lock, both threads waited forever. The walk now uses `RtlVirtualUnwind` only while the thread is suspended.
- Startup still blocks the GUI thread for 0.6 to 2.5 s before the first frame (window creation, QML type loading, the external URL guard reading 368 protocol keys from the registry). Not addressed here.
- Left for the playlist page's owner: `CollectionPageModel::RefreshDownloads` walks every row on each `DownloadProgressChanged` (302 ms in debug on 427 tracks).

## Tasks (from the plan)

- [ ] 9.7.1–9.7.4 Measure and record each budget
- [ ] 9.7.5 Profile with ETW/WPA and the QML profiler

## Open questions / to fill in during implementation

- Exact definition of "interactive" for warm start (first frame with library rows? input accepted?).
- Reference machine spec for measurements.
- Which ETW providers and WPA profiles to standardise on.
- Whether measurements run in CI or only by hand before a release.

## Lyrics view (2026-11-26, Phase 8 UI, ADR-0044)

```mermaid
flowchart LR
    FA["FrameAnimation<br/>(one per visible view)"] --> T["LyricsModel::tick (C++)"]
    T -- "every 100 ms" --> C["backend clock"]
    T --> I["interpolate: anchor + elapsed"]
    I --> L["Locate once"]
    L --> E{"changed?"}
    E -- "line" --> CL["cursorChanged: ~40 delegates re-check isActive"]
    E -- "word" --> FW["fillWordChanged: active line's words"]
    E -- "fill" --> PR["progressChanged: one word's clip width"]
```

**What a frame costs.** The view runs one `tick()` per display frame while playing (four a second while paused, none while hidden). A tick reads a monotonic timer, reads the backend clock at most every 100 ms, calls `Locate` once and emits only what changed. Delegates read the per-frame fill only when they are the active line, and inside it only the word the wipe is in reads `fillProgress` (`fillWord` has its own signal). So a frame re-evaluates one binding and one clip width; a line change re-evaluates `isActive`/`isPast` on the built rows (a few times a minute).

**Measured (Debug build, dev box, 60 Hz display, `ytm_lyrics_tests`):**

| What | Result | How |
|---|---|---|
| `LyricsModel::tick` | **1.35 µs** per frame (120 lines) | `TickCostPerFrame`: 20,000 ticks in a loop |
| Full screen, playing, animated background | 239 frames in 4 s, mean 16.62 ms, p50 14.1, p99 25.9, max 26.9 ms | `ScreenshotsAndFrameTiming` (`YTM_SCREENSHOT_DIR` set): frame-swap intervals, the real clock path |
| Full screen, playing, no background | 239 frames, mean 16.65 ms, max 32.6 ms | same |
| Paused, animated background | 239 frames, mean 16.65 ms, max 35.1 ms | same |
| New 66-line document to first frame | model 81 ms, first frame 154 ms | same; once per track |

**Before/after found while measuring.** The first delegate had a `FontMetrics`, a `Behavior` on each word's opacity and a wrapper item per word: an 11-line document took 92 ms in the model reset and 181 ms to the first frame. One `FontMetrics` per view, one opacity `Behavior` per row (words bind to it) and a single lazily filled clipped `Text` for the wipe brought a 66-line document to 81 / 154 ms. Debug QML is several times slower than release; the release number is to be recorded at the Phase 9 profiling pass (9.7.5). The background is one ALU-only fragment shader stepped by a `NumberAnimation` (no JS per frame); turning it off changed nothing measurable.

## Startup animation (2026-11-26, plan 9.11.3, ADR-0085)

![The startup animation](diagrams/startup-mark.svg)

```mermaid
sequenceDiagram
    participant M as main()
    participant Q as QML (Main.qml)
    participant S as StartupSplash overlay
    participant E as Engine worker
    M->>E: Engine::Create (session + warm-start library load on a worker)
    M->>Q: loadFromModule(Main)
    Q->>S: Loader creates the overlay (unless reduced motion / start hidden)
    par overlay plays (<= 1.2 s, 0.6 s warm)
        S->>S: FrameAnimation: shader progress, name clip
    and window works underneath
        E-->>Q: library snapshot, account, pages
        Q->>Q: clicks and keys reach the window (overlay takes no input)
    end
    S->>S: done (time up, any key/click, or wall-clock safety timer)
    S-->>M: Startup.report: frames, elapsed, worst frame
```

**Cost model.** One full-window `Rectangle` and one quad (22 % of the shorter side) with an ALU-only fragment shader: three signed-distance arcs and a circle, `fwidth` antialiasing, no textures. The name reveal is a clipped `Text` (a scissor rect): no glyph re-layout per frame. Nothing in it runs JavaScript per frame except the `FrameAnimation` handler (a few arithmetic operations). It adds nothing to the 800 ms budget: the window, the engine and the warm-start load don't wait for it, and with reduced motion it is never created.

**Measured (Debug build, dev box, 60 Hz display, cold start with an empty `YTM_DESKTOP_HOME`, from the log line `Startup animation: …`):**

| Run | Result | Notes |
|---|---|---|
| Debug, cold start (1.2 s) | 72 frames in 1729 ms (41.7 fps average), worst frame 562.8 ms | The long frames are the GUI thread building the first pages (debug QML) at the same time; the animation's clock caps a step at 100 ms, so it slows instead of skipping. Before that cap, the first interval (window creation) ended the animation in one frame (found while measuring, fixed). |
| Release | **pending** | The dev box stopped exposing windows during this session (locked session: Qt reported "window was never exposed", frames stop). Re-measure on an unlocked desktop at the 9.7.5 profiling pass: run `out\dist\Unrecorded\ytm-desktop.exe` with an empty `YTM_DESKTOP_HOME` and read the log line. |

**Found while measuring:** with no frames rendering (locked session, display off) the overlay stayed on its last frame forever. A wall-clock `Timer` (duration + 1 s) now ends it regardless of rendering.

## Listening stats (2026-11-26, plan 13.1, ADR-0111)

```mermaid
flowchart LR
    R[("daily_rollups<br/>(day, video_id)")] -->|"one range scan"| A["C++ aggregate:<br/>per track, per day, totals"]
    TA[("track_artists + artists")] -->|"one scan"| C["credits map"]
    P[("plays")] -->|"one table scan<br/>(hours, or everything<br/>when AI plays are excluded)"| A
    A --> S["summary: top lists, new tracks/artists,<br/>streaks, most-played day, personality"]
    C --> S
```

**Budget:** a full-year `StatsService::GetSummary` over 100k plays in **< 200 ms** (the AI_AND_MCP §1 budget for Liner Notes), with and without "exclude AI plays". Checked by `StatsService.PerfBudgetYearSummaryOver100kPlays` (release builds assert 200 ms; debug asserts 1 s).

**Data set:** 100,000 plays of 5,000 tracks by 800 artists, spread uniformly over 365 days and 24 hours (≈ 95k rollup rows: the worst case for rollups, since almost no two plays share a day and track).

| Version | Build | Rollups path | Excluding AI plays | Notes |
|---|---|---|---|---|
| v1: six SQL queries (CTE over rollups, joins, `GROUP BY`, `MIN(day)` firsts) | Debug | 5726 ms | 12355 ms | Each query re-scanned and re-joined the rollups |
| v1 | Release | 657 ms | 1422 ms | |
| v2: one rollup scan, credits map, "heard before" via the rollups' (day, video) key, C++ aggregation | Debug | 794 ms | 1692 ms | |
| v2 | Release | 412 ms | 835 ms | 360 ms of it was the hour histogram walking the `started_at` index (one B-tree seek per row) |
| **v3: `plays NOT INDEXED` for ranges over 31 days; the AI-excluding path is one plays pass that also yields the hours** | **Release** | **44 ms** | **36 ms** | Shipped. Table scan 20 ms vs index walk 360 ms for the same 100k rows |

Machine: dev box (Win 11), under load from parallel builds. The 31-day threshold keeps the index for short ranges (`today`, `last_7_days`), where it reads a few hundred rows.
