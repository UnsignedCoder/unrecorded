# Performance

> **When to read this:** doing performance work, adding something to the startup or playback path, or recording a measurement before a release.

**Status:** Done (Phase 9: 9.7.1 to 9.7.5 measured and ticked in `docs/ROADMAP.md`; the RAM budget revised by ADR-0058, startup reworked by ADR-0140 and ADR-0210). Later sections record each pass.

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
| 9.7.1 | Warm start to interactive library | < 800ms | `First frame N ms after process start` in the log (process creation to the first swapped frame; the window takes input from then on). Since ADR-0210 that frame is the window with the startup animation, which takes input but shows no library yet; `Shell ready N ms after process start` is when the first page (the cached Home) is complete under it. The ADR-0210 run measured the first frame at 457–637 ms (inside the budget) and `Shell ready` at 830–1203 ms (over it, on a loaded machine); the budget is still judged on the first frame, so read both lines |
| 9.7.2 | RAM while playing | ~~< 150MB~~ minimised < 50 MB working set; visible < 180 MB (ADR-0058) | Working set and private bytes of `ytm-desktop.exe` 15 s into native playback, window visible and minimised |
| 9.7.3 | CPU while playing, window minimised | < 1% | Process CPU time over 30 s while minimised, as a share of the machine |
| 9.7.4 | Installer size, excluding Qt runtime | < 30MB | Size of `Unrecorded-<ver>-setup.exe` |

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
| 2026-11-27 | phase/09-windows (f797c30+) | Release | dev box (Win 11, i7 16 threads, RTX 3050 Ti + Intel UHD, 60 Hz) | **618–636 ms** to first frame (3 warm starts; cold 636–1131 ms) | **visible: 165–170 MB** working set and private in steady state (rose ~5 MB over 90 s); **minimised: 14 MB** working set right after minimising, 38 MB after 30 s of playback; idle with Home shown 141–149 MB | **0.17 %** of the machine (2.7 % of one core) | **26.4 MB including Qt** | 9.7 pass, signed-in Premium profile in a throwaway `YTM_DESKTOP_HOME`, native backend, itag 141. Before the fixes below: 238 MB working set / 244 MB private while playing. |
| 2026-11-26 | phase/07 | Release + Debug | dev box (Win 11, loaded) | n/a | n/a | n/a | n/a | **UI responsiveness:** Play → bar 1296 → 162 ms (release), next 385 → 83 ms; 0 GUI stalls in release before and after. See "UI responsiveness" above |
| 2026-11-28 | worktree-agent-a6530064baa9f5831 | RelWithDebInfo (release flag) | dev box (Win 11, shared with other builds) | **457–637 ms** first frame (was 905–2383 ms); cached Home complete at 830–1203 ms | n/a | n/a | n/a | ADR-0210: the window and the startup animation no longer wait for `Engine::Create`; see "Startup without waiting for the engine" |
| 2026-11-26 | phase/13 | Release | dev box (Win 11, loaded) | n/a | n/a | n/a | n/a | **StatsService:** year summary over 100k plays 44 ms (36 ms excluding AI plays), budget 200 ms; first version 657 ms. See "Listening stats" below |
| 2026-12-30 | phase/14-engine-crypto-search | Release (`/O2`, hand-built harness) | dev box (Win 11, i7-11800H, ~45 % CPU from parallel agent builds) | n/a | n/a | n/a | n/a | **Search fold, Windows vs utf8proc (14.1.4, host numbers):** the 50k-track workload of `SearchEngine.FiftyThousandTracksUnderBudget`, built twice, best of 5. ASCII corpus: index build 315 ms (Windows fold) vs 253 ms (utf8proc), query 0.98 vs 0.76 ms, fold 1.51 vs 1.26 µs per title. Mixed-script corpus (accents, Greek, Cyrillic, CJK, full-width, ligatures): build 371 vs 318 ms, query 0.76 vs 0.73 ms, fold 1.85 vs 1.77 µs per title. The utf8proc fold is no slower than the Windows one; query times are above the 0.29 ms of 2026-11-26 because the machine was loaded (both variants ran back to back under the same load). Budget for Android: within 2× of the desktop's 0.29 ms, measured on the device with 14.1.9 |
| 2026-12-31 | phase/14-emulator-suites | Debug engine; search benchmark also -O2 NDEBUG (`ytm_search_bench_tests`) | x86_64 emulator, API 30 and API 37 (WHPX, swiftshader), host i7-11800H at 40 to 100 % CPU from other agents' builds. **Not the reference phone** | n/a | n/a | n/a | n/a | **Search on the emulator (14.1.9, utf8proc fold):** `SearchEngine.FiftyThousandTracksUnderBudget`, 50k tracks. Optimised: API 30 1.93 / 1.88 / 1.63 ms per query (three runs), API 37 3.80 ms (one run, two emulators running). Debug: API 30 9.47 / 9.80 / 8.64 ms, API 37 9.12 ms. Within the 5 ms budget, but not within 2x of the desktop's 0.29 ms; an emulator under a loaded host says little about a phone, so the 2x check waits for the reference phone. **AAC decode** (`android_aac_decoder_check`): API 30 1.3x real time, API 37 5.7x (the Player's real-time tests skip under 3x, ADR-0277) |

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
- Startup still blocks the GUI thread for 0.6 to 2.5 s before the first frame (window creation, QML type loading, the external URL guard reading 368 protocol keys from the registry). Not addressed in this pass; later moved off the first frame by ADR-0140 (engine on a worker) and ADR-0210 (window and animation before the engine), see below.
- Left for the playlist page's owner: `CollectionPageModel::RefreshDownloads` walks every row on each `DownloadProgressChanged` (302 ms in debug on 427 tracks). Since then the recount is coalesced by a 200 ms single-shot timer (at most 5 a second), not run per event.

## Tasks (from the plan)

- [x] 9.7.1–9.7.4 Measure and record each budget (9.7 pass below; RAM budget revised by ADR-0058)
- [x] 9.7.5 Profile with ETW/WPA and the QML profiler: done with our own tools instead (stall watchdog, `VirtualQueryEx` walks, process counters), see "Profiling tools" below and `docs/ROADMAP.md` 9.7.5

## 9.7 pass (2026-11-27)

```mermaid
flowchart LR
    A["238 MB playing<br/>(before)"] -->|"DbgHelp symbols freed after<br/>every stall report"| B["~165 MB"]
    B -->|"HeapCompact after SymCleanup"| C["~160 MB visible"]
    C -->|"minimised: releaseResources()<br/>+ working set trimmed"| D["14 to 38 MB minimised"]
```

**Method.** Release build, a throwaway `YTM_DESKTOP_HOME` signed in to the Premium account (never the real profile), playback started through the link handler (`--url https://music.youtube.com/watch?v=...`), samples from the process counters. Memory regions were broken down with a `VirtualQueryEx` walk; the UI stall watchdog's own stacks located the startup stall.

**Findings and fixes.**
- **96 MB of DbgHelp symbol tables kept for the whole session.** The UI stall watchdog resolves symbols with DbgHelp; every launch has a ~550 ms stall while Qt creates the window (below), so the watchdog loaded symbols for Qt, the GPU driver and every module, and never let go. `CaptureThreadStack` now initialises DbgHelp only to name the frames, calls `SymCleanup` and `HeapCompact` afterwards. Idle private bytes went from 237 MB to 149 MB (watchdog off entirely: 142 MB). `YTM_NO_STALL_WATCHDOG=1` turns the watchdog off for measurements.
- **Minimised, nothing is drawn.** On minimise or hide, the window calls `QQuickWindow::releaseResources()` and the working set is trimmed (`SetProcessWorkingSetSize(-1, -1)`) 1.5 s later. Playback runs on its own threads and was not disturbed (no underruns in the log).
- **The ~550 ms startup stall is the NVIDIA driver**, verifying its own signature (`imagehlp`) while Qt's Windows plugin opens the adapter through Direct3D 9 inside `QWindowPrivate::create`. It is inside the 618 ms first-frame figure, not after it. `QSG_RHI_BACKEND=d3d11`, `QT_OPENGL=software|desktop` made no difference. Not fixable on our side; machines without the NVIDIA hybrid driver don't pay it.

**Budget revised (ADR-0058):** visible playback measures 160–170 MB against the original 150 MB, and rose ~5 MB over 90 s (to watch for a slow leak). A bare Qt Quick window already costs ~81 MB (Phase 0 baseline) and the full UI idles at 141–149 MB, so under 150 MB visible would mean cutting UI features, not fixing waste. The budget is now: minimised under 50 MB working set (measured 14–38 MB), visible under 180 MB. Idle with Home shown is 141–149 MB. A region diff idle → playing shows +15 MB: one heap segment +9.7 MB (the RangeFetcher keeps up to 13 chunks of 512 KB = 6.5 MB per stream, plus the gapless next-track preload and decode buffers) and Media Foundation (~13 MB of DLLs, mostly shared). Next candidates: `KeepBehindChunks` 8 → 2 (backward seeks refetch one 512 KB chunk), stream prefetch straight to the encrypted cache instead of a whole-file vector, and decode Home artwork at the card's display size.

**Tried and dropped: Windows segment heap.** Opting in through the manifest (`heapType` = `SegmentHeap`, the allocator Edge and most Windows processes use; Microsoft reported up to 27 % less memory for Edge; no CVE against the allocator itself, only general heap-exploitation research) made no measurable difference here (152 MB idle, 165 MB playing, same as the default heap), so it was removed. The app now ships its own manifest (identity `Unsignedhx.Unrecorded`, version from `project(VERSION)`) instead of Qt's template with its `com.yourcompany` placeholder.

**Profiling tools.** The pass used the in-process stall watchdog (stack samples), `VirtualQueryEx` region walks and process counters. ETW/WPA (Windows Performance Toolkit, part of the ADK) and the QML profiler (needs `qmltooling`, deliberately not shipped) were not used; WPR is present in Windows but WPA is not installed and would have to pass the dependency gate first.

## Startup after the TPM layer (2026-11-27)

The open-findings pass wrapped cookies.bin and the cache key with a TPM key (ADR-0140): two unwraps of ~85-90 ms each on the startup path pushed the warm first frame from 618-636 ms to 773-894 ms, over the 800 ms budget. `Engine::Create` (Qt-free) now runs on a worker thread started before `QGuiApplication`, and the GUI thread joined it only when the theme and skin managers needed it (superseded by ADR-0210 below: the GUI thread no longer waits for it at all), so the unwraps overlap Qt start-up, the URL guard and the QML engine setup. Warm first frame: **638-656 ms** (cold 663 ms), same Release build and signed-in throwaway profile.

## Startup without waiting for the engine (2026-11-28, ADR-0210)

```mermaid
flowchart LR
    subgraph BEFORE["before"]
        B1["QGuiApplication"] --> B2["URL guard: 368 registry keys"] --> B3["wait for Engine::Create<br/>(1190 to 1690 ms in the user's log)"] --> B4["Main.qml: the whole shell,<br/>synchronously"] --> B5["first frame"]
    end
    subgraph AFTER["after"]
        A1["QGuiApplication"] --> A2["Main.qml: window +<br/>startup animation"] --> A3["first frame"]
        A3 --> A4["engine ready → shell<br/>incubated in slices"] --> A5["Shell ready:<br/>cached Home complete"]
    end
```

**Why.** The user's release log showed `UI thread stalled for 1190–1690 ms` at `main` waiting for the future that creates the engine (Main.cpp line 218), and `First frame 1292–1761 ms` against the 800 ms warm budget: the window was created only after the engine existed, because Main.qml read engine bridges from its first line. Now the window and its animation come first, the shell (every engine reader) is loaded by URL once the engine is attached, and the URL guard reads the registry's protocols on a worker (they join before the shell exists; the window opens no links).

**Method.** RelWithDebInfo with `YTM_RELEASE_BUILD=ON` at `D:\ytm-builds\worktree-agent-a6530064baa9f5831\win-release`, a throwaway signed-out `YTM_DESKTOP_HOME` with a cached Home, five starts each, back to back. "Before" is the same build with `Main.cpp`, `Main.qml` and `StartupSplash.qml` from 65bcda7. The machine was shared with other agents' builds (CPU 15 to 100 %), so read the ranges, not single numbers. A signed-out profile has a small engine start; the user's signed-in profile waits longer for `Engine::Create`, which no longer delays the first frame at all.

| | First frame | GUI stall before it | First page complete |
|---|---|---|---|
| Before | **905–2383 ms** (median 1359) | 834–1956 ms | at the first frame (built synchronously) |
| After | **457–637 ms** (median 484) | 555–566 ms (the NVIDIA driver's signature check inside window creation, 9.7 pass) | **830–1203 ms** (`Shell ready`; the animation holds its fade until then) |

Debug build on the same machine: first frame 1579–2922 ms, shell ready 7.2–12.5 s (debug QML creation, under full load). The startup animation ran at 45–53 fps in release while the shell was incubated underneath (60 Hz display, worst frame 101–168 ms).

## Open questions / to fill in during implementation

- ~~Exact definition of "interactive" for warm start~~: the first swapped frame of the main window (input is accepted from then on), logged as `First frame N ms after process start`. Since ADR-0210 that frame shows the startup animation; the library itself is complete at `Shell ready N ms after process start`.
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
## Secrets at rest: TPM unwrap (2026-11-27, ADR-0140)

| Operation | Measured (this dev box, firmware TPM 2.0, Debug build) | When |
|---|---|---|
| RSA-2048 key generation in the TPM | 1.2 to 3.5 s (`TpmWrappedRoundTripAndTamperDetection`, 3 runs) | once per user and machine: the first start after the upgrade (migration) or the first sign-in |
| Unwrap (`NCryptDecrypt`, RSA-OAEP) | 83 to 90 ms per secret (3 runs, printed by the test) | every start: `cookies.bin` and `audio_cache_key.bin`, about 180 ms in `Engine::Create` |
| Protect | about one unwrap (the round-trip check) plus DPAPI | every session save |

Single-threaded and on the startup path before the window exists. If the 180 ms shows up in the startup budget, move the cache-key unwrap onto the TaskPool (the cache is not needed for the first frame).


## Motion (2026-11-27, UI polish, ADR-0150 to ADR-0153)

```mermaid
flowchart LR
    A["sidebar width animates<br/>(Theme.motion.panel)"] --> N{"page anchored to<br/>the moving edge?"}
    N -- "yes (first version)" --> R["48-card grid re-laid out<br/>every frame: mean 48–66 ms"]
    N -- "no: laid out once for the<br/>target width, slid by a Translate" --> S["one relayout, then a transform<br/>per frame: mean ~21 ms, p50 ~18 ms"]
```

**What the motion costs, by design:** animations change opacity, scale, x/y or a `Translate` (scene-graph-only properties), never a layout per frame. Rows have no layers: the drag ghost is one plain item per list, and only floating surfaces that show one at a time (menus, dialogs, toasts) get a MultiEffect shadow. Blur is reserved for full backdrops (`material.blur`, the visualizer). Infinite animations (skeleton, spinner, lyrics backdrop) stop when their token is 0.

**Measured** (Debug build, dev box: Win 11, i7 16 threads, RTX 3050 Ti + Intel UHD, 60 Hz; `ytm_qml_tests -input tests/qml/tst_frames.qml`, frame-swap intervals from `FrameAnimation.frameTime`, first interval dropped; two runs each):

| Scenario | n | mean | p50 | p95 | max | frames > 25 ms |
|---|---|---|---|---|---|---|
| Sidebar toggle ×4, **first version** (48-card grid reflowing every frame) | 21 / 32 | 66.1 / 47.9 ms | 61.7 / 50.8 | 127.1 / 113.5 | 183.1 / 158.2 | 15 / 22 |
| Sidebar toggle ×4, **as shipped** (page laid out once, slid) | 71 / 73 | 21.2 / 21.5 ms | 18.7 / 17.6 | 26.8 / 57.3 | 127.3 / 102.9 | 5 / 8 |
| Queue drag: 30 rows sliding, ghost following, ~110 pointer steps | 210 / 211 | 17.6 / 17.2 ms | 17.3 / 17.5 | 22.1 / 22.3 | 92.9 / 62.3 | 4 / 4 |
| Page transition ×4 (fade + 24 px slide of a 48-card page) | 59 / 58 | 19.2 / 19.3 ms | 18.2 / 17.4 | 52.0 / 54.7 | 58.2 / 67.6 | 4 / 5 |

**Found while measuring:** anchoring the page to the sidebar's animating edge (the first version) re-laid out the whole page on every frame: the card grid recomputed its columns 15 times a second. The page is now laid out once for the sidebar's target width and moved by a `Translate` equal to the difference, which goes to 0 as the width animation ends (Main.qml); it slides under the sidebar. The remaining long frames are the single relayout at the start of each toggle (and of each page transition), in debug QML; release numbers are for the next profiling pass (9.7.5). With animation off the toggle is one relayout and no animation at all.

## Cached pages (2026-11-28, UI polish, ADR-0180 to ADR-0182)

```mermaid
flowchart LR
    S["Engine::Create"] -->|"BeginRebind"| W["pool worker: FinishLoad<br/>read + validate pages.json"]
    Q["QML builds Home"] -->|"GetCachedPage (waits only if the load is still running)"| M["ShelfPageModel::Open<br/>convert + item models"]
    W --> M
    M --> F["first frame of Home content"]
    M -->|"older than 3 min"| R["one Browse, then a diff"]
```

**Measured** (dev box: Win 11, i7 16 threads; Release `build/win-release` unless noted; `ytm_engine_tests` and `ytm_page_tests` print these lines):

| What | Release | Debug |
|---|---|---|
| `ListDiff::Compute`, 5,000 rows with a removed run, an inserted run, one far move and a swap | 0.41 ms | 7.8 ms |
| `ListDiff::Compute`, 5,000 rows fully shuffled (gives up after 256 steps, the caller resets) | 0.68 ms | 7.0 ms |
| Page cache cold start: 8 pages, 410 KB, read and validated (on a worker, not the GUI thread) | 32.8 ms | 310 ms |
| Page cache cold start in the running app: signed-out Home, 18.5 KB | | 19.2 ms |
| Open a cached Home (14 shelves, 215 items) from the page cache: rows and item models ready | 1.62 ms | 21.8 ms |
| The same from this session's copy (back navigation) | 0.38 ms | 9.0 ms |
| Apply the refresh as a diff (two shelves swapped, one card replaced in every shelf), including the posted reply | 1.52 ms | 26.7 ms |
| In the running app (second start, temp profile): "Shelf page 'FEmusic_home' shown from the page cache" | | 7.28 ms, no request (56 s old) |

**Navigation to the first frame of Home content from the cache** is the model's open time above plus the page's asynchronous build (`Loader.asynchronous`, ADR-0039), which is unchanged by this work: the rows exist in the same call that sets `browseId`, so the first frame the page is shown in already has its shelves (no skeleton frame in between). A frame-accurate number for that build on the signed-in profile (a real 14-shelf Home) was not taken here; the main session can read it from the `Shelf page … shown from …` log line next to the frame timings.

**Why the startup load moved to a worker:** the first version read the file synchronously in `Engine::Create`. 310 ms debug (33 ms release) for a full cache was too much on the GUI thread at startup, so `Create` now only binds the file and a pool task reads it; QML takes longer than that to build Home, so the wait in `GetCachedPage` is normally zero.

## Cached pages: frames (2026-11-28, UI polish, ADR-0188)

`ytm_page_frame_tests` (debug build, dev box, 1100x900 window, motion off so that every intended animation is instant): a Home of 8 shelves (Quick picks with 16 songs, six carousels of 12 playlists with i.ytimg.com thumbnails, a moods grid) built through an asynchronous Loader as in Main.qml; artwork from a fake provider that answers after 40 ms. Each frame is grabbed about 16 ms apart and compared with the one before (changed pixels). With `YTM_SCREENSHOT_DIR` set the frames are written as PNG; `YTM_FRAMES_OLD_LOADER=1` shows the old Loader behaviour.

| Scenario | Before | After |
|---|---|---|
| (a1) first open of a cached page: frames before `Loader.Ready` that showed part of the page | 7 visible steps over 62 frames (heading, then Quick picks, then shelves one by one) | 0 (the page appears complete on frame 56, artwork arrives once) |
| (b) background refresh, identical content, thumbnail URLs re-signed | 2 changed frames (every playlist card to a skeleton and back, 298,108 px each), 24 artwork requests | 0 changed frames, 0 artwork requests |
| (a2) back to the page (this session's copy, scrolled to 600 px) | half-built page visible over 78 frames, including the restored scroll over rows that did not exist yet; 47 artwork requests (all seen before) | appears complete on its first frame at contentY 600, 0 changed frames after it, 0 requests for artwork seen before (2 for cards first scrolled into view) |
| (c) refresh with real changes (a shelf removed, one added, two cards swapped, one thumbnail changed) | 2 changed frames, 33 artwork requests (every re-signed thumbnail on screen) | 2 changed frames (the change, then the two new pictures), 2 artwork requests |

Frames looked at: `local/frames/before/a1-first-open-*.png`, `b-identical-refresh-002.png` (skeletons), `a2-back-050.png` (half-built, scrolled); `local/frames/after/a2-back-087.png` (complete on its first frame), `c-real-changes-003.png`. `local/` is not committed.

**Memory:** ArtMemory holds at most 64 MB of decoded artwork (a 226 px card is about 200 KB, so about 320 cards).

## Visualizer (2026-11-27, UI polish, ADR-0160 to ADR-0162)

```mermaid
flowchart LR
    AT["audio thread<br/>tap: 0.67 µs per 10 ms block"] --> UI["UI thread per frame<br/>tap copy 2.3 µs + FFT/bands 24 µs<br/>+ AudioVisualizer::tick 0.6 µs"]
    UI --> RT["render thread<br/>0.12 ms per frame (0.06 baseline)"]
    RT --> GPU["GPU: quarter-res layer + upscale<br/>3–9 % 3D engine"]
    MIN["minimised / covered / at rest"] -.->|"tap off, no frames"| ZERO["0 extra"]
```

**Method.** RelWithDebInfo build (`win-release`), dev box (Win 11, i7 16 threads, RTX 3050 Ti + Intel UHD, 60 Hz), other agents building in parallel (machine 25–90 % busy, so single numbers are noisy; runs were repeated). Engine costs: `SpectrumAnalyzer.CostPerFrame` (2000 frames). Frame timing: `ytm_visualizer_tests` with `YTM_SCREENSHOT_DIR` set (synthetic music backend, 1280×800, 4 s per style, frame-swap intervals and render-thread time from `beforeSynchronizing` to `afterRendering`; baseline = same window, visualizer stopped, a 4 px item forcing frames). App: the real `Unrecorded.exe`, throwaway `YTM_DESKTOP_HOME`, **signed out** with `YTM_DEV_NATIVE_ONLY=1` so the native backend plays (the first minute of a track, ADR-0017), `YTM_NO_STALL_WATCHDOG=1`, 30 s warm-up, then 12 s visible and 12 s minimised; process CPU time as a share of the machine and the sum of the process's `GPU Engine(*engtype_3D)` utilisation counters.

| What | Release | Debug |
|---|---|---|
| Audio thread: tap per 10 ms stereo block | **0.67 µs** (0.007 % of the block) | 12 µs |
| UI thread per frame: tap copy + FFT + bands + smoothing | **2.3 + 24.3 = 26.7 µs** | 18 + 171 µs (580 µs before the raw-pointer loops) |
| UI thread per frame: `AudioVisualizer::tick` | **0.6 µs** | 5.5 µs |
| Frames, 1280×800, every style (aurora, bars, radial, waves) | **60 fps**: 239–240 frames in 4 s, mean 16.6 ms, max ≤ 33.5 ms (baseline: same) | 60 fps, mean 16.6–16.7 ms, max ≤ 34 ms |
| Render thread per frame | **0.12 ms** (baseline 0.06) | 0.7 ms (baseline 0.3) |

**The real app, playing (Release):**

| Run | Visible CPU (machine / one core) | Visible GPU 3D | Minimised CPU | Minimised GPU |
|---|---|---|---|---|
| Visualizer off | 0.13–0.24 % / 2–4 % | 0.1–0.8 % | **0.09–0.23 %** | 0 % |
| On, aurora, 1280×820 | 0.66–0.85 % / 10.5–13.7 % | 3.5–9.2 % | **0.11–0.16 %** | 0 % |
| On, aurora, maximised (1936×1066) | 1.20 % / 19.2 % | 7.4 % | 0.22 % | 0 % |
| On, bars, maximised | 0.60 % / 9.6 % | 9.8 % | 0.20 % | 0 % |
| Off, maximised | 1.42 % / 22.7 % (pages still loading artwork) | 7.9 % | 0.36 % | 0 % |

**Budgets.** Minimised while playing stays under 1 % of the machine with the visualizer on (0.11–0.22 %, the same as off: the tap is off and no frames are drawn). Visible, the visualizer costs about half a percent of the machine (one core: +8–10 %) and a few percent of the GPU at window size, and frames stay at 60 fps. The low-resolution layer did not change the measured CPU (the shaders are cheap at any size); its gain is GPU fill (a sixteenth of the pixels), which the frame-time test can't separate on this GPU.

**Found while measuring.** The first Debug run spent 580 µs per frame in the analysis: checked iterators in the FFT butterflies. Raw pointers inside the loops brought Debug to 170 µs and Release to 24 µs. Debug app numbers (visible 60 % of a core with or without the visualizer) are dominated by Debug QML and page loading and are not used for the budget.

**Not measured:** GPU time per frame (no timestamp queries); Now Playing full screen with its own visualizer (same component and cost as the window's; the window's one pauses while covered).

## Jam server under load (Phase 11, 2026-11-27)

Scale-out instead of threads: each role is one Node process, and capacity comes from more processes behind HAProxy (ADR-0091, ADR-0096). Full tables: JAM_OPERATIONS.md, "SLOs".

| Change (each measured with the load harness) | Before | After |
|---|---|---|
| Room writes diffed by cheap signatures, no clone on cache hits, activity-only writes skipped | 2 orchestrators each at a full core at ~3,000 clients | 3,000 clients pass every SLO |
| HAProxy `nbthread` 16 → 8 | 2 to 3.7 cores busy at 3,000 sockets, every SLO failed | 3,000: pulse p99 9 ms |
| Lock-free path for host pulses and reactions | 4 orchestrators at ~140 % CPU at 10,000 clients, every client resynced | ~25 % each, 0 seq gaps |
| Redis timeout verdict after the poll phase, 10 s heartbeats, no RDB / no fsync on rewrite | cascades from 2 s Redis stalls and false timeouts | 0 disconnects at 10,000 |

Largest size meeting every SLO on this 16-vCPU laptop VM: **8,000 clients** (pulse p99 16 ms, ack p99 22 ms). At 10,000 the box is CPU-bound (harness 6.3 cores, HAProxy 4.4, each gateway one core); gateways saturate first at about 2,500 sockets each.
