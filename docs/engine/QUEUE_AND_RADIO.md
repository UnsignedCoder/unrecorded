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
        RD["radio RDAMVM…"]
        SR["search result"]
    end
    CTX --> QM["QueueModel"]
    QM --> NX["next endpoint<br/>up next"]
    NX --> QM
    QM -->|"near the end"| RC["RadioContinuation<br/>autoplay"]
    RC --> QM
    QM --> QP["QueuePersistence<br/>survives restart"]
    QM --> PF["AudioCacheManager<br/>prefetch next 2–3"]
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

## The last song after a restart (v16, ADR-0221)

```mermaid
sequenceDiagram
    participant C as PlaybackController
    participant E as Engine
    participant F as queue.json
    C->>E: snapshot (Playing / Paused, song, position)
    E->>F: "resume": {video_id, position_ms}<br/>at once on pause or song change, else every 15 s
    Note over E,F: next start
    F->>E: LoadQueue + ReadResume (validated)
    E->>C: Cue(position) (0 if another song, hostile, or within 3 s of the end)
    C-->>E: snapshot: Paused at position, Source empty (nothing loaded)
    Note over C: TogglePause / SetPaused(false): load from position<br/>Seek: moves the cue · any other load or Stop: drops it
```

- The player shows the queue's current song, paused where it was, the moment the app opens. No stream is resolved, nothing is reported to YouTube and no history row is written until the user presses play; then it loads from the saved position.
- `queue.json` gains an optional `"resume": {"video_id", "position_ms"}` (11-character id, 0 to 24 h; anything else is ignored, so older files and hand edits are safe). It is written only while it matches the current item. Saves are serialised, and never cross an account switch (`IdentityBoundFile`, ADR-0225): the throttled resume save runs on the pool beside the queue's own saves and beside `ApplyIdentity`, so the content is produced and written under the lock the switch holds while it moves to the next account's file, empties the queue and loads that file.
- An account switch restores that account's last song the same way.

## Design decisions

- **Context sources:** playlist, album, artist, radio (`RDAMVM…`), search result. The UI shows "playing from" this context.
- **Start radio on a song** (`Engine::PlayRadio`) asks `next` for the watch playlist `RDAMVM<videoId>` (`RadioPlaylistFor`), as YouTube Music's own button does, and keeps that id for the continuation. Until 2026-11-28 it sent no playlist id, and `next` then answers with the song alone: the radio played one track and stopped. Checked live: with the id the answer holds a full queue plus a continuation; without it, one song.
- **Up next** comes from the `next` endpoint, with radio/autoplay continuation when the queue runs out.
- **Shuffle can be undone:** the original order is kept so unshuffle restores it.
- **Repeat:** off / all / one.
- **Edits:** play next, add to queue, reorder, remove, clear.
- **Persisted** across restarts.
- Queue changes drive AoT cache prefetch (next 2–3 tracks) and gapless pre-resolve (15 s plus the fade ahead). The track pre-resolved is `PeekNext`, the same item the queue would advance to; an edit re-targets it within a tick, and after the fade starts `AdvanceTo` follows the audio (ADR-0247, AUDIO_PIPELINE.md "Gapless and crossfade"). As built, nothing calls `NeedsMore`/`AppendRadio`: a radio arrives as one full list and isn't extended at its end.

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
- ~~Whether "play next" items survive a shuffle toggle in place.~~ Answered (review batch 4): they do. Play next while shuffled is also remembered right after the current track in the original order, so turning shuffle off still plays it next.
- Persistence format and file location (`settings.json` vs. its own file).

## PlaybackController (2026-11-26)

```mermaid
flowchart TD
    CMD["UI / CLI command<br/>(queued, never blocks)"] --> W["controller worker thread"]
    W --> C{"cached?"}
    C -- yes --> NC["native: LoadSource(cache)<br/>source = cache"]
    C -- no --> O{"online?"}
    O -- no --> SK["skip to next playable<br/>(bounded by queue size)"]
    O -- yes --> B{"startup choice"}
    B -- native --> N["NativeBackend.Load"]
    B -- fallback --> F["FallbackBackend.Load"]
    N -- "ShouldRetryOnFallback" --> F
    N & F & NC --> P["Play + PlaybackReporter.Begin<br/>(native; cached plays fetch tracking first when online)"]
    P --> E["backend Ended -> QueueModel.Next()"]
    P --> PF["prefetch thread: next 2 uncached<br/>DownloadStream -> AudioCacheManager.Store"]
```

- **One worker thread** runs every command in order. A 1 s tick feeds the reporter, re-plans prefetch when the queue revision changes, and publishes `PlaybackSnapshot` (current item, state, position, source `native`/`fallback`/`cache`, ad flag, online flag, last error).
- **Prefetch** runs on its own thread. A queue edit cancels a download that is no longer wanted. A track that failed is not retried this session. It is disabled when signed out, because a whole-track download can't succeed past the ~1 minute cut-off (ADR-0017).
- **Previous** restarts the track after 3 s, like every player. The 3 s test uses the last published position (at most one tick old), so the decision is made on the caller's thread.
- **Load requests answer at once, and only the newest one loads (ADR-0039).** `PlayCurrent`, `PlayIndex`, `Next` and `Previous` move the queue on the caller's thread, bump a load generation and publish the new item as `Loading` (title, art and the queue item's duration) before they return. The worker then loads only the newest generation: queued older requests are dropped, a stream that finishes resolving after a newer request is not started, and the skip-unplayable loop stops as soon as the user asks for something else. `Stop` cancels a queued load. While a load is pending, ticks and backend callbacks don't overwrite the snapshot with the previous track. Snapshot deliveries are serialised (`PublishOrder`), so the UI never sees them out of order even though the pending one comes from the caller's thread.

```mermaid
sequenceDiagram
    participant UI as GUI thread
    participant C as PlaybackController
    participant W as worker
    UI->>C: Next() x4 (fast)
    C-->>UI: snapshot: track 5, Loading (each call, same frame)
    Note over W: still resolving track 1
    W->>W: track 1 resolved, generation is stale: not started
    W->>W: commands for tracks 2-4: stale, skipped
    W->>W: resolve + play track 5
    W-->>UI: snapshot: track 5, Playing
```
- **Safety:** backend callbacks only queue work; the destructor joins both threads and detaches the callbacks.
- **Tests:** a scripted fake backend plus the real encrypted cache in a temp folder: advance on Ended, fallback retry rules, offline cache-only playback, prefetch ahead with no retry of failures, Previous. The fake backend can hold a load open (a slow resolve) to test the pending snapshot, rapid nexts resolving only the last track, and Stop cancelling a queued load. 300 repeated runs, 0 failures. `ytm-cli play` runs on it (live: native playback while prefetch was attempted).
- **Known gap:** the first track of a session is not cached (only tracks that were "upcoming" get prefetched), and cached plays have no loudness (it isn't stored in the inventory yet) and no stats ping (no fresh tracking URLs offline).
