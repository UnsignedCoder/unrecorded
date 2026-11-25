# Qt UI

> **When to read this:** working in `app/`: the EngineBridge, list models, routing, QML components or pages.

**Status:** Planned (Phase 6). Pages and the player UI land in Phase 7.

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
