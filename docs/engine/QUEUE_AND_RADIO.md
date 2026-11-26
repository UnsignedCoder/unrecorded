# Queue and radio

> **When to read this:** touching queue semantics, shuffle/repeat, radio/autoplay continuation, or queue persistence.

**Status:** Core implemented on `phase/05-library` (see ROADMAP Phase 5 for what remains). As-built details: ADR-0015 (cache format), `engine/Public/{Library,Cache,Queue,History}`.

## How the queue fills

```mermaid
flowchart LR
    subgraph CTX["Context source"]
        PL["playlist"]
        AL["album"]
        AR["artist"]
        RD["radio RDAMVMâ€¦"]
        SR["search result"]
    end
    CTX --> QM["QueueModel"]
    QM --> NX["next endpoint<br/>up next"]
    NX --> QM
    QM -->|"near the end"| RC["RadioContinuation<br/>autoplay"]
    RC --> QM
    QM --> QP["QueuePersistence<br/>survives restart"]
    QM --> PF["AudioCacheManager<br/>prefetch next 2â€“3"]
    QM --> AU["Player<br/>pre-resolve 15s ahead"]
```

## Repeat and shuffle

```mermaid
stateDiagram-v2
    direction LR
    state Repeat {
        [*] --> Off
        Off --> All: toggle
        All --> One: toggle
        One --> Off: toggle
    }
    state Shuffle {
        [*] --> Ordered
        Ordered --> Shuffled: shuffle, original order kept
        Shuffled --> Ordered: unshuffle restores order
    }
```

## Design decisions

- **Context sources:** playlist, album, artist, radio (`RDAMVMâ€¦`), search result. The UI shows "playing from" this context.
- **Up next** comes from the `next` endpoint, with radio/autoplay continuation when the queue runs out.
- **Shuffle can be undone:** the original order is kept so unshuffle restores it.
- **Repeat:** off / all / one.
- **Edits:** play next, add to queue, reorder, remove, clear.
- **Persisted** across restarts.
- Queue changes drive AoT cache prefetch (next 2â€“3 tracks) and gapless pre-resolve (15s ahead).

## Tasks (from the plan)

- [ ] 5.1.1 Context sources
- [ ] 5.1.2 Up next from `next`, radio/autoplay continuation
- [ ] 5.1.3 Shuffle (undoable), repeat off/all/one
- [ ] 5.1.4 Play next, add to queue, reorder, remove, clear
- [ ] 5.1.5 Persistence across restarts
- [ ] 7.3 Queue panel (UI): drag reorder, remove, "playing from", save queue as playlist

## Open questions / to fill in during implementation

- When to fetch the radio continuation (how many tracks before the end).
- How `music/get_queue` and `next` interact for album and playlist contexts.
- Whether "play next" items survive a shuffle toggle in place.
- Persistence format and file location (`settings.json` vs. its own file).
