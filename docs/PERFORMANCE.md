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

## Tasks (from the plan)

- [ ] 9.7.1â€“9.7.4 Measure and record each budget
- [ ] 9.7.5 Profile with ETW/WPA and the QML profiler

## Open questions / to fill in during implementation

- Exact definition of "interactive" for warm start (first frame with library rows? input accepted?).
- Reference machine spec for measurements.
- Which ETW providers and WPA profiles to standardise on.
- Whether measurements run in CI or only by hand before a release.
