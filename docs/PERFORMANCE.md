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
| Lyrics highlight | within Â±100ms | M8 |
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
| 2026-11-26 | phase/07 | Release + Debug | dev box (Win 11, loaded) | n/a | n/a | n/a | n/a | **UI responsiveness:** Play → bar 1296 → 162 ms (release), next 385 → 83 ms; 0 GUI stalls in release before and after. See "UI responsiveness" above |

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
