# Qt UI

> **When to read this:** working in `app/`: the EngineBridge, list models, routing, QML components or pages.

**Status:** 6.2 bridge + models implemented (2026-11-26). Design system, shell and pages follow (6.3 to 6.8, Phase 7).

## Bridge and models

```mermaid
flowchart LR
    subgraph ENG["engine"]
        API["EngineApi"]
        BUS["EventBus"]
        TC["ThumbnailCache"]
    end
    subgraph BR["app/src/bridge"]
        EB["EngineBridge<br/>Q_PROPERTY + signals"]
        M["QAbstractListModels<br/>TrackList, Shelf, Queue,<br/>SearchResults, Playlists"]
        IP["ImageProvider<br/>async"]
        PE["PaletteExtractor<br/>dominant + vibrant"]
    end
    subgraph QML["app/qml"]
        TH["Theme singleton"]
        SH["shell: title bar, sidebar,<br/>search, StackView"]
        PG["pages"]
        PB["player bar"]
    end
    BUS -->|"queued connections<br/>to GUI thread"| EB
    EB --> M
    QML -->|commands| EB
    EB --> API
    M -->|"canFetchMore / fetchMore<br/>continuations"| QML
    TC --> IP --> QML
    IP --> PE --> QML
```

## Routing

```mermaid
stateDiagram-v2
    [*] --> Home
    Home --> Explore
    Home --> Library
    Library --> Playlist
    Library --> Album
    Album --> Artist
    Artist --> Album
    Home --> Search
    Search --> Playlist
    Search --> Artist
    Playlist --> NowPlaying
    note right of Home
        StackView with back/forward history,
        mouse buttons 4 and 5
    end note
```

## Design decisions

- **Shell:** frameless window with a custom title bar that supports Windows Snap Layouts (`WM_NCHITTEST` on the maximize button). Sidebar nav, top search bar, StackView router with back/forward history, player bar slot and offline banner.
- **Design system:** `Theme` singleton loaded from theme JSON (colours, typography, spacing, radii, motion). Components: Button, IconButton, Slider (with buffered range), Chip, Card, TrackRow, ShelfCarousel, Grid, ContextMenu, Dialog, Toast, Tooltip, Skeleton loaders, TabBar. Material Symbols icons, bundled Inter font.
- **Own design:** YTM pages in the browser are checked only for information completeness. No YouTube logos or assets.
- Phase 6 can run against a `MockEngine` fed by fixtures.

## Pages (Phase 7)

| Page | Contents |
|---|---|
| Player bar | art, title/artist links, like/dislike, prev/play/next, shuffle, repeat, seek with buffered range + hover time, volume, device picker, expand |
| Now Playing | large art on palette background; tabs Up next / Lyrics / Related |
| Queue panel | drag reorder, remove, "playing from", save as playlist |
| Home / Explore | shelves with continuations, mood chips, quick picks; new releases, charts with country picker, moods and genres |
| Library | Playlists, Songs, Albums, Artists, Subscriptions; sort; instant local filter |
| Playlist | header, play/shuffle/radio, download pin, **in-playlist search**, owner edits |
| Album / Artist | subscribe, top songs, discography, similar artists |
| Search | suggestions, recent searches, filter chips, **Library / YouTube Music scope toggle** |
| History, Settings, Mini player | see plan 7.10, 7.12, 7.13 |

Context menus everywhere: play next, add to queue, add to playlist, start radio, go to album/artist, like, download, share link. Error UX: toasts, retry, fallback banner, region-unavailable state.

## Tasks (from the plan)

- [ ] 6.2 EngineBridge, GUI-thread marshalling, list models
- [ ] 6.3 ImageProvider, PaletteExtractor
- [ ] 6.4 Design system
- [ ] 6.5 App shell
- [ ] 6.8 Qt Quick Tests, shell screenshots
- [ ] 7.1–7.14 Pages (table above)

**Exit M7:** a full session (browse, play, queue edits, like, add to playlist, search in a playlist, settings) runs with no CLI.

## Open questions / to fill in during implementation

- Page size per `fetchMore` call.
- Palette extraction algorithm and caching per artwork.
- Mini player: separate `QQuickWindow` sharing models, or its own bridge instance?
- Keyboard shortcut map (shared with accessibility work in Phase 9).

## As built: bridges and models (6.2)

```mermaid
flowchart LR
    subgraph Engine threads
        EV["EventBus events"]
        CB["Completion callbacks"]
    end
    subgraph GUI thread
        EB["EngineBridge (singleton)<br/>account · backend · online · sync"]
        PB["PlayerBridge (singleton)<br/>now playing · transport · 250 ms poll"]
        M["TrackListModel · ShelfPageModel<br/>QueueListModel · LibraryModel"]
        QML["QML pages / skins"]
    end
    EV -- "PostToGui (queued, QPointer-guarded)" --> EB & PB & M
    CB -- "PostToGui" --> M
    EB & PB & M --> QML
    QML -- "Q_INVOKABLE commands" --> EB & PB & M
```

| Type | QML | What it does |
|---|---|---|
| `EngineBridge` | singleton | `signedIn`, `accountName/Handle/Photo`, `premium`, `backend` + `backendReason` + `showFallbackBanner`, `online`, `syncing` + `syncStatus`, `libraryRevision`; `signIn()`, `signOut()`, `syncLibrary()`, `searchLibrary(q, playlistId)`, `playTracks(tracks, i, title)`, `playRadio(id)`, `rateTrack(id, like/dislike/none)`, `isPlayable(id)`; `toast(message)` signal |
| `PlayerBridge` | singleton | `state`, `playing`, `hasTrack`, `track` (map), `position`/`duration` (ms), `source` (native/fallback/cache), `ad`, `lastError`, `volume`; `togglePause/next/previous/seek/stop/setVolume` |
| `TrackListModel` | element | `kind` (playlist/album/liked) + `sourceId` → rows of tracks, `header` map, `loading`/`error`; `playAt(i)`, `shuffleAll()` |
| `ShelfPageModel` | element | `browseId` (home, explore, ...) → rows of shelves (title, strapline, moreBrowseId, cards[], tracks[]); `chips`, `topResult`; `search(q, chip)`; continuations via `canFetchMore`/`fetchMore` |
| `QueueListModel` | element | queue rows (track keys + itemId, userAdded, source, current), `currentIndex`, `shuffle`, `repeat`, `contextTitle`; `playIndex/remove/move/clearUpcoming/playNext/addToQueue` |
| `LibraryModel` | element | `section` (playlists with Liked music first, albums, artists, subscriptions) → cards; live on LibraryUpdated |

Rules, as built:
- **One row convention:** every model is a `VariantListModel`, whose rows are maps and whose keys are the roles, with the same keys as `Convert::ToVariant`. Delegates and skins read `model.title` and so on, and `get(i)` returns a whole row (to pass back to `playTracks`).
- **Threading:** nothing touches a bridge property off the GUI thread. Every callback or event goes through `PostToGui`, a queued invocation that is dropped if the object is gone (tested).
- **Stale replies:** each load carries a generation number, so switching playlists mid-load never shows the old one (tested with out-of-order worker replies).
- **Lifetime:** `main()` creates the Engine, sets `AppContext`, then creates and destroys QML inside a scope, so every bridge subscription is gone before the Engine shuts down.
- **Tests:** `ytm_app_tests` (QtTest, offline, injected loaders): 8 cases, all passing.
- **Live check (2026-11-26):** the app started signed out, the backend event reached QML ("fallback, signed out"), and home loaded 0.8 to 1.4 s after start (screenshot in `local/`). Five fresh-profile launches all loaded home and exited with code 0. The very first launch showed home still loading after 14 s and an empty log. It hadn't crashed (it was still running later; Info lines were simply still buffered), and the slow first load did not reproduce. The logger now flushes warnings too, so a real crash leaves its last warnings on disk; minidumps arrive with 9.9.

