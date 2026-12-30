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

## Startup: the window first, the engine after (ADR-0210)

```mermaid
sequenceDiagram
    participant W as engine worker
    participant R as registry worker
    participant G as GUI thread
    participant L as type loader thread
    W->>W: Engine::Create (TPM unwraps, library, page caches)
    R->>R: ExternalUrlGuard::RegisteredSchemes
    G->>G: QGuiApplication, URL guard (fixed schemes), theme, skins
    G->>G: Main.qml: window, chrome, startup animation
    Note over G: first frame (input accepted)
    W-->>G: Engine ready (a waiter thread posts AttachEngine)
    G->>G: AppContext::SetEngine, registry schemes guarded, Desktop.Attach
    G->>G: Startup.engineReady = true
    G->>L: Loader.setSource(AppShell.qml)
    L-->>G: types compiled
    G->>G: StartupIncubation: 10 ms slices between animation frames
    Note over G: shell + cached Home complete ("Shell ready")
    G->>G: animation fades over the page, incubation handed to the window
```

`Main.qml` is only the window: its colour, `WindowChrome`, the shell `Loader` and the startup animation. Everything that reads the engine (every bridge, model, page, the title bar, the player bar) lives in `shell/AppShell.qml`, which the Loader creates from its URL once `Startup.engineReady` is true. So **no QML ever touches a null engine**: the singletons that need `AppContext::GetEngine()` are first referenced from inside the shell. Loading by URL (not an inline `AppShell {}`) keeps the shell's whole type tree out of Main.qml's own load, so the first frame doesn't wait for it either.

- `main()` decides `Startup.startHidden` (autostart with close-to-tray, 9.6) from settings.json before QML exists, by the same rule as `Desktop.startHidden`.
- `StartupIncubation` is the engine's incubation controller until the shell's first page is complete: it incubates in 10 ms slices from a zero timer, so the shell is built at about two thirds of the GUI thread while the animation keeps its frames (Qt's window controller would give it a third of a frame, about 5 ms, and stretch the build over seconds). Then `HandOver` installs the window's controller, which builds pages as before (ADR-0039).
- The animation holds where its fade would begin until `contentReady` (at most 8 s), so the fade reveals the cached Home, never an empty window. A key or click still skips it.
- `Desktop` (Windows integration) attaches with the engine, before the shell: links and toasts it raises meanwhile (the launch link, a second launch's) wait until the shell calls `Desktop.routesReady()`, then open in order.
- The window has no caption until the shell's title bar registers with `WindowChrome` (the whole window is client area for those frames). A shell that fails to load quits, like a Main.qml that fails.
- Log lines (9.7.1): `First frame` (the window with the animation), `Engine attached`, `Shell ready` (the first page complete). Numbers in `docs/PERFORMANCE.md` "Startup without waiting for the engine".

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
- ~~Keyboard shortcut map~~: see Accessibility (9.8) below.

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
| `EngineBridge` | singleton | `signedIn`, `accountName/Handle/Photo`, `premium`, `backend` + `backendReason` + `showFallbackBanner`, `online`, `syncing` + `syncStatus` + `syncTrigger` (v8), `libraryRevision`; `signIn()`, `signOut()`, `syncLibrary()`, `searchLibrary(q, playlistId)`, `playTracks(tracks, i, title)`, `playRadio(id)`, `rateTrack(id, like/dislike/none)`, `isPlayable(id)`; `toast(message)` signal. Accounts (1.7.3): `accounts` (rows of name, handle, byline, photo, selected, brand, hasChannel, disabled, authUser; no page ids or emails), `accountsLoading`, `switchingAccount`, `refreshAccounts()`, `switchAccount(row)`, `identityChanged(degraded)` signal |
| `PlayerBridge` | singleton | `state`, `playing`, `hasTrack`, `track` (map), `position`/`duration` (ms), `source` (native/fallback/cache), `ad`, `lastError`, `volume`; `togglePause/next/previous/seek/stop/setVolume` |
| `TrackListModel` | element | `kind` (playlist/album/liked) + `sourceId` → rows of tracks, `header` map, `loading`/`error`; `playAt(i)`, `shuffleAll()` |
| `ShelfPageModel` | element | `browseId` (home, explore, ...) → rows of shelves (title, strapline, moreBrowseId, cards[], tracks[]); `chips`, `topResult`; `search(q, chip)`; continuations via `canFetchMore`/`fetchMore` |
| `QueueListModel` | element | queue rows (track keys + itemId, userAdded, source, current), `currentIndex`, `shuffle`, `repeat`, `contextTitle`; `playIndex/remove/move/clearUpcoming/playNext/addToQueue` |
| `LibraryModel` | element | `section` (playlists with Liked music first, albums, artists, subscriptions) → cards; live on LibraryUpdated |

Rules, as built:
- **One row convention:** every model is a `VariantListModel`, whose rows are maps and whose keys are the roles, with the same keys as `Convert::ToVariant`. Delegates and skins read `model.title` and so on, and `get(i)` returns a whole row (to pass back to `playTracks`).
- **Threading:** nothing touches a bridge property off the GUI thread. Every callback or event goes through `PostToGui(Guard, work)`. The `QPointer` guard is created **on the GUI thread when the request is made** (captured as `Self` in the callback), the work is posted to the application object, and the guard is checked only on the GUI thread. The first version built the guard from `this` on the worker thread, which is undefined behaviour if the object was already deleted (a closed page, or an EventBus listener called from a publish snapshot just after unsubscribing). It was fixed in 6.3 and the regression is tested.
- **Stale replies:** each load carries a generation number, so switching playlists mid-load never shows the old one (tested with out-of-order worker replies).
- **Lifetime:** `main()` creates the Engine, sets `AppContext`, then creates and destroys QML inside a scope, so every bridge subscription is gone before the Engine shuts down.
- **Tests:** `ytm_app_tests` (QtTest, offline, injected loaders): 8 cases, all passing.
- **Live check (2026-11-26):** the app started signed out, the backend event reached QML ("fallback, signed out"), and home loaded 0.8 to 1.4 s after start (screenshot in `local/`). Five fresh-profile launches all loaded home and exited with code 0. The very first launch showed home still loading after 14 s and an empty log. It hadn't crashed (it was still running later; Info lines were simply still buffered), and the slow first load did not reproduce. The logger now flushes warnings too, so a real crash leaves its last warnings on disk; minidumps arrive with 9.9.

## Artwork and palette (6.3)

```mermaid
flowchart LR
    QML["Image { source: EngineBridge.artUrl(url, 226) }"] --> P["image://thumb provider<br/>(async response)"]
    P --> E["Engine::GetThumbnail<br/>ThumbnailCache: host allowlist,<br/>disk + memory LRU"]
    E --> D["DecodeImage on the worker<br/>≤4096 px, ≤64 MB decoded,<br/>scaled while decoding"]
    D --> T["texture on the GUI thread"]
    PX["PaletteExtractor { source: url }"] --> E
    D --> PAL["ExtractPalette: 48 px, 4-bit buckets<br/>dominant · vibrant · muted · dark (7:1 for white text)"]
```

- **Provider:** `image://thumb/<sizePx>/<percent-encoded https URL>`. Only https is accepted, and the engine's ThumbnailCache enforces the image-host allowlist. Decoding runs on the worker thread, never on the GUI thread.
- **Decompression bombs:** `DecodeImage` reads the header first and refuses anything over 4096 px per side, then decodes with a 64 MB allocation limit and scales during decode. Tested with a 5000 px PNG and with garbage bytes.
- **Palette:** dominant is the largest colour bucket. Vibrant favours saturation (score S²·V·√share, buckets under 0.5 % ignored). Muted is low saturation. Dark keeps the dominant hue and darkens it until white text has at least 7:1 contrast (WCAG AAA), which Now Playing, lyrics and share cards rely on.
- **Bug found by the test:** vibrant first excluded colours with value ≥ 0.98, which dropped the brightest saturated accents (the test's orange). Near-whites already fail the saturation test, so the cap was removed.
- **Live check:** on Explore, album cards load artwork through the provider, and each card gets its own dark backdrop and vibrant swatch (`local/reference/app/6.3-artwork-palette.png`).
- **Screenshot gotcha:** Qt Quick stops rendering while its window isn't exposed, so `PrintWindow` returns the last frame. Two apparent "home never loaded" runs were stale frames; the model log showed home applied 1.5 s after start. Bring the window to the foreground before capturing.

## Design system (6.4)

```mermaid
flowchart TB
    T["Theme (C++ singleton)<br/>colours · font · spacing · radius · motion<br/>allowlisted JSON tokens"] --> C
    I["design/icons/*.svg<br/>own set, white, 42 glyphs"] --> IC["Icon.qml<br/>MultiEffect colorization"]
    IC --> C
    subgraph C["Components (QtQuick.Templates)"]
        B["Button · IconButton · Chip · TabBar"]
        S["Slider (buffered ranges, hover time)"]
        K["Card · Artwork (masked) · TrackRow"]
        L["ShelfCarousel · CardGrid"]
        M["ContextMenu/MenuItem · Dialog · ToolTip · ToastHost · Skeleton · Label · FocusRing"]
    end
```

- **Module:** the UI is a static QML module `YtmDesktop` (`ytm_ui`): bridges, models, Theme, the components and icons. The app links it with `Q_IMPORT_QML_PLUGIN(YtmDesktopPlugin)`, and the test runners link the same library.
- **Accessibility:** every interactive component is a Templates control, so it gets keyboard activation and an `Accessible` name (icon buttons use their tooltip). `FocusRing` draws only for keyboard focus (`visualFocus`).
- **Theme tokens** (`Theme.*`): colours `background`, `surface`, `surfaceRaised`, `overlay`, `textPrimary/Secondary/Disabled`, `accent`, `accentText`, `divider`, `hover`, `pressed`, `focus`, `danger`, `success`; `fontFamily`; `font.{caption,body,title,headline,display}`; `spacing.{xs..xxl}`; `radius.{s,m,l,pill}`; `motion.{fast,normal,slow}` (0 = reduced motion). Validation: hex colours only, numbers in range, the font is a plain name, unknown keys are reported (unit test with 8 malicious or invalid entries).
- **Gotchas found while building it (all fixed):**
  - The `Qt` global (`Qt.size`, `Qt.resolvedUrl`) failed at runtime in this compiled static module during 6.4 ("Qt was a singleton at compile time..."), so the first components used relative urls and per-axis `sourceSize`. That no longer holds: `Qt.resolvedUrl` loads the shell in `Main.qml`, and `Qt.callLater`, `Qt.point`, `Qt.rgba`, `Qt.tint`, `Qt.locale` and `Qt.openUrlExternally` are used across the UI. The early workarounds stay where they still read well; their comments no longer claim the global fails (review batch 4).
  - The icon generator emitted a duplicate `stroke-width` (invalid XML, blank icon). It now validates every SVG.
  - Qt's own messages were not in our log. `main()` now routes them to LogUI, which is how both issues above were found.
  - A `Behavior` fade on artwork froze half-way when the window wasn't exposed, leaving it dimmed. It was removed. Rounded corners are verified by pixel sampling (corner = background, inside = full-brightness art).
  - The mood/genre parser put browse params in `Card::Subtitle`, so the UI showed a base64 token. Moved to `Card::BrowseParams` (engine API v2), with a regression test.
- **Live check:** a gallery of every component on real Explore and Home data (`local/reference/app/6.4-design-system.png`).

## App shell (6.5)

```mermaid
flowchart TB
    subgraph Window["Window (frameless to Qt, native caption/resize styles to Windows)"]
        TB["TitleBar: back · forward · SearchField · account · min / max / close"]
        SB["Sidebar: Home · Explore · Library · playlists (LibraryModel)"]
        PG["Loader ← Router.current: ShelfPage · TrackListPage · LibraryPage · ..."]
        BN["Banners: offline · fallback player"]
        PB["PlayerBar: transport · seek (buffered) · now playing · volume"]
    end
    WC["WindowChrome (C++ native event filter)"] -- "WM_NCHITTEST: caption / HTMAXBUTTON / edges / client" --> Window
```

**WindowChrome (6.5.1).** The window stays frameless to Qt but keeps `WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZEBOX`, so Windows provides resize, Aero Snap, the shadow, rounded corners and animations. `WM_NCCALCSIZE` removes the system title bar (maximised windows are inset by the frame size). `WM_NCHITTEST` answers per point:

| Where | Answer | Effect |
|---|---|---|
| window edges and corners (not maximised) | `HTLEFT` ... `HTBOTTOMRIGHT` | native resize |
| the QML maximise button | `HTMAXBUTTON` | **Windows 11 Snap Layouts flyout on hover**; the click and hover state are handled in C++ (`WM_NC*BUTTON*`) and exposed as `maximizeHovered` / `maximizePressed` |
| title bar, outside `interactiveItems` | `HTCAPTION` | drag, double-click to maximise, system menu |
| everything else | `HTCLIENT` | normal QML input |

Verified live by sending `WM_NCHITTEST` to the running window at 9 probe points (all as expected), and by `tst_windowchrome.qml`.

Bugs found while building the shell (all fixed):
- `nativeEventFilter` called `winId()` per message. After Qt destroyed the native window during close, that re-created it mid-teardown and crashed (0xC0000409). The HWND is now cached once and dropped on `WM_NCDESTROY`.
- `windows.h` defines `IsMaximized`, which renamed our method. It's now `IsWindowMaximized`.
- Stale QML build output from the old module layout shadowed the compiled module ("Component is not a type"). See BUILD.md.
- `id: router` plus `router: router` bound each page's property to itself (qmllint `id-shadows-member`). The window-level ids are now `appRouter`, `windowChrome` and `appTitleBar`.

**Routing (6.5.2).** `Router.qml` holds `current`, `backStack` and `forwardStack` (bounded to 50). `go()` clears forward history, and a repeat of the current destination is ignored. `openCard()` maps card kinds to routes: album/single → album, playlist → playlist (VL prefix stripped), artist → artist, mood → browse with params. Pages are rebuilt on navigation, so their models reload. Back and forward work from mouse buttons 4/5, Alt+Left/Right and the title-bar arrows. Ctrl+L, Ctrl+F or `/` focus search; F5 syncs the library; Space plays or pauses.

**Slots (6.5.3).** Below the content sit the offline banner (`EngineBridge.online`) and the "playing through YouTube's own player" banner (`showFallbackBanner`, plan 3.7), then the PlayerBar, which Phase 7.1 completes.

**Pages wired so far:** `ShelfPage` (Home, Explore, mood/More pages, search results with chips and top result; continuations on scroll), `TrackListPage` (playlist/album/liked: header with play and shuffle), `LibraryPage` (tabs + grid); Phase 7 replaced the artist placeholder with `ArtistPage` and added `ChartsPage` (see "Home, Explore, playlist, album and artist pages").

## Library, search and history (7.6, 7.9, 7.10)

```mermaid
flowchart LR
    subgraph TB["TitleBar"]
        SF["SearchField"] --> SS["SearchSuggestions popup<br/>(never takes focus)"]
        SS --- SSM["SearchSuggestionsModel<br/>debounce 250 ms · 1 in flight<br/>prefix cache · recent (settings.json)"]
    end
    SSM -->|"GetSearchSuggestions"| ENG["Engine"]
    SSM -->|"SearchLibrary (instant)"| ENG
    SF -->|"submit → addRecent"| R["Router: search {query, scope}"]
    R --> SP["SearchPage"]
    SP -->|"YouTube Music"| SPM["ShelfPageModel.search(q, chipParams)"]
    SP -->|"Your library"| LM2["LibraryModel songs + all<br/>(filter = query)"]
    SPM --> ENG
    LP["LibraryPage<br/>tabs · sort · filter"] --> LM["LibraryModel<br/>section / filter / sort"]
    LM -->|"snapshot"| LC["LibraryCache (synced)"]
    LM -->|"songs filter"| SE["SearchEngine (Engine::SearchLibrary)"]
    HP["HistoryPage<br/>grouped by local day"] --> HM["HistoryModel"]
    HM -->|"GetListeningHistory · DeleteHistoryPlay ·<br/>ClearListeningHistory (v3)"| HR["HistoryRecorder (listening.db)"]
```

**Library page (7.6).** Tabs Playlists, Songs, Albums, Artists, Subscriptions over one `LibraryModel` (`section`). Songs is every library track once (liked songs first, then playlists in library order) as `TrackRow`s with Play and Shuffle; the other tabs are a `CardGrid`. The filter field narrows instantly: songs through the engine's `SearchEngine` (`Engine::SearchLibrary`, relevance order, diacritics and case folded, prefix on the last token as you type), cards with the same tokeniser (every query token must prefix a word of the title or subtitle). The sort menu offers per tab: Recently added (YTM order, or relevance while filtering), Title A–Z / Z–A, Artist A–Z, Album A–Z (songs) and Newest first (albums). `totalCount` tells "no matches" (with a "Search YouTube Music" action) from "nothing synced" (with Sync now). Signed out with no library on disk, the page shows a designed state (`EmptyState`) explaining the library and offering **Sign in**. Ctrl+Shift+F focuses the filter. The page opens on the tab set in Settings > General "Library opens on" (`library.default_tab`, Playlists by default) every time it is created; the shared `TabBar` applies it once all its buttons exist, because the asynchronous page Loader creates them last to first (ADR-0188: it used to open on Subscriptions).

**Search (7.9).**
- *Suggestions dropdown (7.9.1):* `SearchSuggestions` is a popup under the title-bar field that never takes focus, so typing stays in the field. It shows recent searches (with per-item remove and **Clear**), network suggestions, and up to four instant library matches ("In your library", click plays). Up/Down move the highlight, Enter picks it (or submits the text when nothing is highlighted), Esc clears. `SearchSuggestionsModel` keeps the account safe: a request starts only after 250 ms without a keystroke, only one is in flight (when it lands, only the latest text is fetched), answers are cached per normalised prefix, and a failure is not retried. Recent searches are local (`search.recent` in settings.json, at most 20) and written off the GUI thread (ADR-0031).
- *Filter chips (7.9.2):* the chips come from the search response (Songs, Videos, Albums, Artists, Community playlists, Featured playlists, Podcasts, Episodes, Profiles) behind an **All** chip; a chip re-runs the search with its params. While a chip is active the unfiltered chip set stays (ADR-0030), and a filtered category is laid out as a full list (tracks) or a card grid instead of carousels.
- *Scope toggle (7.9.3):* a `SegmentedControl` switches **YouTube Music** (network search, run once on first show) and **Your library** (local and instant: matching playlists/albums/artists as cards, then songs). Signed out with no library, library scope offers Sign in; no matches offers to search YouTube Music.
- Results open through the Router: cards via `router.openCard` (album, playlist, artist, mood), artist/album links on rows, songs and videos play.

**History (7.10).** `HistoryModel` reads the engine's local listening history (`listening.db`), newest first, so it works signed out and offline. Rows are grouped by the play's own local day (its stored UTC offset): Today, Yesterday, weekday names for the last week, then dates. Each row shows the time, the track (artwork from the library, else the video still: ADR-0031), and a remove button; the row menu is the shared TrackMenu (7.11: play next, add to queue, radio, add to playlist, ...), and a row plays the history from there. **Clear all history** asks first. Removing is optimistic (the row goes at once; a failure reloads), and both deletes go through the engine's residue-free delete APIs (M6). The model reloads shortly after each play ends.

**Design components added:** `EmptyState` (icon disc, headline, body, optional action) and `SegmentedControl` (pill toggle with a sliding highlight; Left/Right keys). The highlight takes its segment from `repeater.itemAt(currentIndex)`, not from the Row's `children`, which also hold the Repeater, and re-reads it on every `itemAdded`/`itemRemoved`. Pages are built by an asynchronous Loader (ADR-0039), so the delegates are incubated one by one and `repeater.count` is already final before they exist: indexing `children` then put the pill under "Your library" on a newly opened search page while "YouTube Music" was selected (fixed in 1.0.1; a binding on `count` alone left no pill at all in the running app). It doesn't slide on the first placement, and an index of -1 hides it. Tests: `tst_search_library.qml` `test_segmentHighlightStartsUnderTheSelectedSegment` (every start index of a three-way control, later changes, a replaced model), `test_segmentHighlightInAnAsynchronouslyBuiltPage` (an asynchronous Loader, as AppShell builds pages, including a whole SearchPage) and `test_newSearchPageHighlightsTheYouTubeMusicScope`.

Verified in the running app (signed out, screenshots in `local/p7-a2d/`): the signed-out Library and History states; live suggestions for "daft pu" with keyboard selection; real network search for "daft punk" with grouped results, the Songs and Albums chips, and the library-scope signed-out state; and, with a synthetic library and history seeded into a temp `YTM_DESKTOP_HOME`, the playlist grid, songs list, "evora" filtering "Évora" across songs and albums, the sort menu, library matches in the dropdown, library-scope results, and the day-grouped History page. Tests: `AppBridgeTests` (library songs/cards filter and sort, suggestion debounce/coalescing/cache, recent-search persistence, history grouping and deletes, search chips), `tst_search_library.qml`, `HistoryRecorderTests` and `ParserTests` (flat search shape).
## Context menus, settings and error UX (7.11, 7.12, 7.14)

```mermaid
flowchart LR
    subgraph Pages["Any page or skin"]
        TR["TrackRow"]
        CD["Card"]
        X["custom item"]
    end
    TR -- "right-click · Menu key · more" --> IM["ItemMenus (QML singleton)<br/>openTrack / openCard"]
    CD -- "right-click · Menu key · more" --> IM
    X -- "ItemMenus.openTrack(track, item, x, y)" --> IM
    IM -- "host (set by Main.qml)" --> MH["MenuHost<br/>TrackMenu · CardMenu · PlaylistPicker"]
    MH --> AC["Actions (ActionBridge)<br/>ids validated"]
    MH --> EB["EngineBridge<br/>radio · like"]
    MH --> RT["Router<br/>go to album / artist"]
    AC --> ENG["Engine: Queue · EditPlaylist ·<br/>CreatePlaylist · SetDownloaded"]
    AC -- "toast(message)" --> TH["ToastHost"]
    SP["SettingsPage"] --> AS["AppSettings (SettingsBridge)<br/>allowlisted keys"]
    AS -- "load · set · save" --> SJ[("settings.json")]
    AS -- "live" --> ENG
    SJ -- "main(): EngineOptions, log levels" --> ENG
    PB["PlayerBridge<br/>unavailable set · playbackError"] --> TH
    PB --> TR
```

### Context menus (7.11): the API for pages

- **Nothing to do for rows and cards.** `TrackRow` and `Card` open the shared menu on right-click, the Menu key and their "more" button (cards show it over the artwork on hover/focus). They still emit `menuRequested` first. Set `autoMenu: false` to handle the menu yourself.
- **Anything else** (a now-playing header, a queue row built from scratch, a skin):
  `ItemMenus.openTrack(track, item, x, y[, extras])` with a track map (model keys: `videoId`, `title`, `artists[{id,name}]`, `albumId`, `albumName`, `like`, ...) or `ItemMenus.openCard(card, item, x, y)` with a card map (`kind`, `browseId`, `playlistId`, `videoId`, `artists`). `(x, y)` are in `item`'s coordinates. Both return false when no host exists (tests). Song/video cards get the track menu.
- **Track menu:** Play next, Add to queue, Start radio, Add to playlist… (picker; signed-out state with a Sign in button; "New playlist" creates a private one and adds), Like / Remove from liked songs, Download / Remove download, Go to album, Go to artist, Copy link, and **Remove from this playlist** when the row passes one (`TrackRow.menuExtras: { remove, removeText }`: TrackListPage sets it on playlists you own, for rows with a setVideoId; the row is looked up by setVideoId when chosen, then `CollectionPageModel::removeAt`, the same edit as the Edit-mode ✕). Entries that don't apply are hidden (hidden `MenuItem`s collapse to 0 height) or disabled (like/download signed out; queue/download for unavailable tracks).
- **Card menu:** Open, Play next / Add to queue (albums and playlists: one `GetAlbum`/`GetPlaylist` request, then the tracks are queued), Start radio (cards with a video id), Go to artist, Copy link.
- **`Actions` singleton (C++):** `queueTracks(tracks, next)`, `queueCollection(kind, id, next)`, `addToPlaylist(playlistId, title, videoIds)`, `createPlaylistWith(title, videoIds)`, `setDownloaded(track, bool)`, `isDownloaded(id)` + `downloadsRevision`, `downloads`, `editablePlaylists` (owned playlists from the library snapshot), `shareUrl(kind, id)`, `copyShareLink(kind, id)`, signal `toast(message)`. Ids are validated before anything reaches the engine or the clipboard (ADR-0032); share links are only ever `https://music.youtube.com/watch?v=`, `/playlist?list=`, `/browse/MPRE...` or `/channel/UC...`.

### Settings (7.12)

### Account switching (1.7.3)

```mermaid
flowchart LR
    TB["TitleBar account button"] -->|click, signed in| AM["AccountMenu<br/>rows · check on current · Account settings"]
    SP["Settings › Account › Switch account"] --> EB
    AM -->|aboutToShow: refreshAccounts()| EB["EngineBridge.accounts<br/>(names only)"]
    AM -->|switchAccount(row)| EB
    EB -->|SwitchIdentity| E["Engine"]
    E -->|IdentityChanged| EB
    EB -->|PersistIdentity| S["settings.json<br/>account.auth_user · account.page_id"]
    EB -->|identityChanged| M["Main.qml: Router.reset + page Loader rebuilt"]
```

- The title-bar button opens `AccountMenu` when signed in (sign-in otherwise). Opening it fetches the list (one rate-limited request); rows show the name and handle with a check on the current identity, brand accounts indented under their Google account.
- QML never sees an identity: it switches by row index, and the bridge keeps the `AccountIdentity` values. A skin can't make the engine act as an arbitrary page id.
- On `identityChanged` the shell drops back/forward (those pages belong to the previous identity), stays on Settings or Themes if that is where the switch happened, otherwise opens the start page, and rebuilds the page Loader so every model reloads. A fallback (`degraded`) also shows the engine's reason as a toast.
- `account.auth_user` and `account.page_id` are written by `EngineBridge::PersistIdentity` (re-read, set, save, like the other writers) and read at startup by `SettingsBridge::ApplyToEngineOptions`, which drops values that fail validation. They are not in `AppSettings`' allowlist, so QML can't write them.

#### Default account (1.7.4)

```mermaid
flowchart LR
    SP["Settings › Switch account<br/>Default badge · Set as default · Clear default"] -->|"setDefaultAccount(row)<br/>clearDefaultAccount()"| EB["EngineBridge<br/>DefaultKey (C++ only)"]
    EB -->|PersistDefaultAccount| S["settings.json<br/>account.default_key"]
    S -->|next start: ApplyToEngineOptions| E["EngineOptions::DefaultAccountKey"]
    E -->|"DefaultAccountUnavailable"| EB
    EB -->|toast| T["Your default account isn't signed in,<br/>so Unrecorded opened NAME."]
    EB -->|"accounts[].isDefault"| AM["AccountMenu: Default badge"]
```

- Rows gain `isDefault` and `canBeDefault` (a row without an account key can't be the default). QML still switches and sets the default by row index; the key itself never reaches QML. `hasDefaultAccount` and `defaultAccountName` (empty while the default isn't in the loaded rows) drive the note and **Clear default**.
- Setting the default takes effect at the next start; it doesn't switch now (use Switch for that). The bridge reads `account.default_key` at construction and ignores anything that isn't 16 lower-case hex digits.
- `MenuItem` (design system) has an optional `badge` (a plain-text outlined accent tag) that the account menu uses for "Default".

`SettingsPage` (route `settings`, sidebar "Settings") binds every control to an `AppSettings` key:

| Section | Keys / actions | Applied |
|---|---|---|
| Account | `EngineBridge.accountName/Photo/premium`, sign in, sign out (confirm dialog); **Switch account** (1.7.3): the session's Google accounts and their brand accounts (indented) from `EngineBridge.accounts`, the current one checked, a Switch button on the others, Refresh; **Default** badge, **Set as default** and **Clear default** (1.7.4, `account.default_key`) | now (default: next start) |
| Playback | `playback.quality` (auto/normal/low), `playback.codec` (auto/aac/opus, stored), `playback.normalize`, `playback.crossfade_seconds` (0..12), `playback.gapless` (stored), `playback.output_device` (from `outputDevices`, enumerated off the GUI thread), `playback.exclusive` | normalise and crossfade live; the rest after a restart |
| Storage | `cache.max_mb` (256 MB..100 GB), folder (read-only), Clear cache (downloads kept), downloads list with Remove | live |
| General | `library.sync_interval_minutes` (manual, 15 min..1 day; signed in only; the engine runs it, plus the focus sync, ADR-0170), `startup.page` (home/explore/library), `library.default_tab` (the tab Library opens on every time: playlists/songs/albums/artists/subscriptions, ADR-0188), `library.layout` (the phone Library's rows or grid: list/grid, set from the page's toggle, not shown in Settings; ADR-0308), Appearance shortcut, `jam.server` (`auto` = the faster of the two built-in servers, `eu-1`, `us-1`, or `custom`; ADR-0186) with `jam.server_url` for Custom (https/wss only, stored) | live / next start |
| Windows (9.1 to 9.6) | `windows.close_to_tray`, `windows.autostart`, `windows.prevent_sleep`, `windows.track_toasts`, `windows.link_protocol` (+ Remove), `hotkeys.<action>` (click, press a chord; `Desktop.hotkeyStatus` shows conflicts), `discord.enabled`, `discord.client_id` (17 to 20 digits). See `docs/PLATFORM_WINDOWS.md` | live (through the `Desktop` singleton) |
| About + updates (9.10.3) | Version (`AppSettings.appVersion`: `x.y.z-dev+<sha>` in dev builds), copyright, `updates.check` (daily, default on), "Check now", status and "View release" (the `Updates` singleton; the banner in `Main.qml` shows a newer release). Notify only, see `docs/PLATFORM_WINDOWS.md` | live |
| Shortcuts | the current key map (display) | |
| Logs | Open folder (only the logs folder, allowed by ExternalUrlGuard), `logs.levels.<Category>` per category | live |
| About | version, API level, PolyForm Noncommercial, third-party licences (from `docs/DEPENDENCIES.md`) | |

`AppSettings.setValue(key, value)` returns `""` or the reason it refused (unknown key, wrong type, out of range, not a choice, insecure Jam URL). It re-reads the file before saving so ThemeManager's and SkinManager's keys survive (ADR-0033). New design components for this page: `Toggle`, `Select` (emits `picked(value)` only on user choice), `TextField`.

### Error UX (7.14)

- **Toasts:** `EngineBridge.showToast(text)` from any page or skin; `Actions.toast`, `AppSettings.toast`, `EngineBridge.toast` and `PlayerBridge.playbackError` all land in the shell's `ToastHost`.
- **Retry:** `ErrorState { detail: model.error; onRetry: model.reload() }` replaces the bare error label on `ShelfPage` (search re-runs the same query) and `TrackListPage`; it adds an offline hint when `EngineBridge.online` is false.
- **Fallback banner:** unchanged, bound to `EngineBridge.showFallbackBanner` (verified wired).
- **Region-unavailable:** the engine's `PlaybackSnapshot.UnavailableVideoIds` feeds `PlayerBridge.isUnavailable(id)` / `unavailableRevision`. `TrackRow` greys such rows, says "Not available in your region" in place of the artists and in its accessible name, and won't play them; the menu disables queueing and download. A skipped unavailable track raises one toast.
- **WebView2 too old:** sign-in failing with `WebViewOutdated` (or the fallback player reporting it) opens a dialog "Update Microsoft Edge WebView2 to sign in" naming `EngineBridge.webViewMinimumVersion` (157.0.4341.46). Closing the sign-in window (`Cancelled`) no longer toasts an error.

**Fixed on the way:** the sidebar never received its router (`item.router !== undefined` is false for an unset `property var`), so its nav clicks threw; Main.qml now checks `"router" in item`. Menu separators drew a 9 px bar; they're a 1 px line now.

**Tests:** `ytm_app_tests` +8 (share links and id validation, actions without an engine, settings validation and persistence, hand-edited values, Jam URL rules, log levels, region-unavailable and playback errors, sign-in failure routing). `tst_menus.qml` (11 cases: menu entries per track/card kind, router navigation, host registration, right-click opens the shared menu with a plain track copy, ErrorState retry, Select, the settings page). Engine: `PlaybackController.ReportsTheCodeAndIdOfTheLastFailure`, `EngineApi.AudioCacheInfoAndDownloadsSignedOut`, extra hostile `settings.json` cases, `Logger::GetCategoryLevel`.

**Live check (signed out, 2026-11-26):** right-click on a Quick picks row opened the track menu; Copy link put `https://music.youtube.com/watch?v=xRVY1QfwMis` on the clipboard with a "Link copied" toast; a playlist card's Add to queue queued 57 songs; the settings page listed the three real output devices, saved `playback.exclusive` with the restart toast, flagged `http://` as a Jam URL, showed all 15 log categories and opened the logs folder in Explorer. Screenshots: `local/p7-*.png`. Not exercised live: downloads, add to playlist and the WebView2/region states (they need a signed-in account or a failing stream; covered by the tests above).

## Home, Explore, playlist, album and artist pages (7.4, 7.5, 7.7, 7.8)

```mermaid
flowchart LR
    subgraph Pages
        SP["ShelfPage<br/>Home · Explore · browse · See all"]
        CP["ChartsPage<br/>country picker"]
        TL["TrackListPage<br/>playlist · album · liked"]
        AP["ArtistPage"]
    end
    subgraph Models
        SPM["ShelfPageModel<br/>continuations"]
        CPM["ChartsPageModel"]
        COL["CollectionPageModel<br/>filter · edits · download · radio"]
        APM["ArtistPageModel<br/>subscribe · shuffle · mix"]
    end
    SP --> SPM -->|"Browse / BrowseContinuation"| E["Engine"]
    CP --> CPM -->|"GetCharts(country)"| E
    TL --> COL -->|"CollectionStore: GetPlaylistFirstPage<br/>+ GetPlaylistContinuation · GetAlbum<br/>SearchLibrary (local)<br/>EditPlaylist · DownloadTracks<br/>PlayWatchPlaylist"| E
    AP --> APM -->|"GetArtist · SetSubscribed<br/>PlayWatchPlaylist"| E
    SP & TL & AP -->|"See all: Router.openMore(id, params)"| R["Router"]
```

**Shelf layouts (ShelfPage).** Song shelves (Quick picks, Song mixes, trending, charts) render as `TrackShelf`: columns of four rows that scroll sideways, the whole shelf queued from the clicked song. Mood/genre buttons render as a five-column grid of `MoodTile`s. A page that is a single big shelf ("See all", new releases, an artist's discography) wraps into a card grid. Everything else is a `ShelfCarousel`. A `lead` component slot sits above the shelves (the charts country picker uses it) and `source` swaps in another model.

**Continuations (7.4).** ListView never calls `fetchMore` by itself (found live: Home stopped after two shelves). ShelfPage asks for the next page whenever the end is within one screen, after each load and on scroll. If a page adds nothing, the automatic fetch stops until the user scrolls again, so a bad token can't loop.

**Home chips** filter Home in place (browse params on `FEmusic_home`), and clicking the selected chip clears the filter. On other pages chips still open the mood category.

**Explore and charts (7.5).** Explore shows YTM's own entry buttons (New releases, Charts, Moods & genres) as mood tiles; `Router.openCard` maps the Charts button to the charts page. `ChartsPageModel` (a ShelfPageModel) loads once after its `country` binding is applied (QQmlParserStatus) through `Engine::GetCharts`. The picker lists the 70 countries YTM itself offers, as parsed from the page (name paired with the ISO code of its `frameworkUpdates` entity), so no country list is hard-coded. Codes are validated in the model and in the engine.

**Playlist and album page (7.7, 7.8): `CollectionPageModel`.**

| Feature | How |
|---|---|
| Header | type, title, owner/artists (links to the artist), privacy (owner only), year, song count, duration (YTM's label, else summed), description; album "Releases for you" carousels under the list |
| Play / Shuffle / Radio | the full list from a row; shuffle starts at a random track with shuffle on; radio = `PlayWatchPlaylist("RDAMPL" + id)` |
| Download (7.7.1) | `download()` queues every available, not-yet-pinned track on the engine's `OfflineDownloader` (ADR-0029); the button shows saved/total and removes the pins when everything is saved. Signed out it only explains. Rows show a downloaded badge |
| In-playlist search (7.7.2) | `filter`: SearchEngine for synced playlists (when the synced copy is at least as long as the page's list), folded local filter otherwise (ADR-0028); typed in the title-bar field (ADR-0038, below); "5 of 100 tracks · from your synced library" |
| Owner edits (7.7.3) | Edit mode (owned + signed in only): move up/down, remove, and a dialog for rename and privacy. Optimistic, reload on failure |

**Artist page (7.8): `ArtistPageModel`.** Header: round art, name, monthly audience, subscribers, description, Shuffle (`ShuffleId`), Mix (`RadioId`) and Subscribe (optimistic, reverts on failure; signed out it explains). Shelves in YTM's order: top songs (one TrackShelf column), albums, singles & EPs, videos, live performances, featured on, playlists, and similar artists as round cards. Every "See all" goes through `Router.openMore(browseId, params)`: `VL…` opens the playlist page, `MPRE…` an album, a bare `UC…` the artist, anything else (discography `MPAD…`, artist sections with params) a browse page, which renders as a grid.

**Bugs found while building it (all fixed):**
- Mojibake (`â€¢`) in the old TrackListModel subtitles; the source is now real UTF-8.
- The shared Dialog had no implicit height (Templates leave it to the style), so a dialog with a list had a 0-high background. It now sums header, content, footer and padding.
- A single-column TrackShelf swallowed wheel events (a horizontal Flickable takes vertical wheels); it's non-interactive when it has nothing to scroll.
- A local `const json* Shelf` in the album parser shadowed the `Shelf` type in a range-for. The new code also keeps the temporary `ShelfPage` alive in a named variable instead of relying on P2718 lifetime extension in range-for.
- Test driving: `mouse_event` clicks landed on whatever window was on top; the drive script now posts messages to the app's own window only.

**Tests:** `ytm_page_tests` (QtTest, 11 cases: folding and token filter, library-search mapping and fallback, every owner edit and its mutation, failure reload, ownership/sign-in/filter guards, downloads, artist shelves and subscribe revert, charts country flow, shelf see-all params), `tst_page_routes.qml` (6 cases: see-all routing, the charts button, TrackShelf columns, MoodTile, the collection page's filter hook, artist page without an engine), and engine `PagesV3.*` + `OfflineDownloader.*`.

**Live check (signed out, 2026-11-26):** Home with a chip and with continuations loaded, Explore, Charts for Nigeria and Brazil with the picker open, an artist page with similar artists and a discography "See all" grid, an EP page with "Releases for you", a 100-track editorial playlist filtered to 5 tracks by "davido", and the signed-out download message. Screenshots in `local/p7/`. Owner edits and real downloads need a signed-in account and were verified with test doubles only.

## Full playlists and the playlist search (7.7.4, 7.7.5, ADR-0037, ADR-0038)

```mermaid
sequenceDiagram
    participant P as TrackListPage + CollectionPageModel
    participant S as CollectionStore (app-wide)
    participant L as Library snapshot
    participant E as Engine (RateLimiter)
    P->>S: Open(kind, id)
    alt loaded this session
        S-->>P: every track at once (memory)
        S->>E: GetPlaylistFirstPage (refresh, 30 s apart at most)
        E-->>S: same count and first tracks: header only
    else in the synced library
        S->>L: FindPlaylist
        S-->>P: library copy at once
        S->>E: GetPlaylistFirstPage (refresh; a short copy loads in full)
    else first visit
        S->>E: GetPlaylistFirstPage
        E-->>S: header + ~100 tracks + token
        S-->>P: reset: rows on screen, "Loading all N songs…"
        loop one request at a time until no token
            S->>E: GetPlaylistContinuation(token)
            E-->>S: ~100 tracks (folded for the filter on the worker)
            S-->>P: appended(from, count): one beginInsertRows
            S->>E: QueueModel::ExtendContext (if play started early)
        end
        S-->>P: complete: header count / duration cover everything
    end
```

**Why it was a chunk.** YTM now wraps a playlist shelf's continuation token in a `commandExecutorCommand` next to a "Reload for updates" popup; the parser looked for a bare `continuationCommand`, found nothing, and every playlist (and every library copy the sync stored) stopped at 100 tracks. Public playlist headers also start with "2.8k views", which was read as the track count (28). Both are fixed in the parser (`PagesV3.PublicPlaylistSkipsViewsAndFindsTheWrappedContinuation`), and the incremental library sync re-fetches copies that are short of their count.

**`CollectionStore`** (`app/Public/Models/CollectionStore.h`) owns the lists, keyed `kind:id`. The fetch is the store's, not the page's: leave mid-load and come back, and it has kept going; play early, and the queue keeps growing (`FollowQueue` → `QueueModel::ExtendContext`, which stops once the context changes). Memory is bounded (16 lists or 60,000 tracks, least recently used first; an entry on screen, loading or feeding the queue is never evicted) and one collection stops at 25,000 tracks. A batch that fails keeps what loaded and offers "Try again", which resumes from the failed token.

**`CollectionPageModel`** reads tracks straight from the store entry: `rowCount/data/get` index a `Visible` vector, so nothing per row is built on the GUI thread. New batches are one `beginInsertRows` each (no reset); with a filter active only the batch's matches are inserted. Each track's folded "title artists album" text comes from the engine worker that delivered it. Downloads are counted incrementally per batch, recounts after download events are coalesced (200 ms), and a download started mid-load also queues the later batches. New properties: `loadingAll`, `complete`, `loadedCount`, `expectedCount`, `loadAllError`, `retryLoadAll()`.

**The title-bar search on a playlist page (ADR-0038).** `Main.qml` hands the title bar the current page as its `scope` when the page has `searchScopeName`. Then:

| | |
|---|---|
| Placeholder | "Search in <playlist name>" |
| Typing | filters the page instantly (`setSearch`), no suggestions dropdown and no suggestion requests |
| Enter | matches: moves into the list; none: searches YouTube Music |
| "Search YouTube Music" button | same text as a global search (the query stays in the field) |
| No match | inline "No matches in this playlist: Search YouTube Music for '<text>'" ("yet (still loading)" while batches arrive) |
| Settings > General | `search.playlistFallbackToGlobal` (default off): searches YouTube Music by itself 900 ms after typing stops, once the playlist is fully loaded |
| Ctrl+F | focuses the title-bar field (now in playlist mode) |

Leaving the page clears its filter text. Other pages keep the global search unchanged.

**Tests.** `ytm_page_tests`: a 5,200-track playlist streams in as 51 sequential continuations (never two in flight), one insert per batch and no resets; the filter covers later batches; reopening is instant and an unchanged refresh costs one request; a changed refresh swaps in whole; a short library copy shows at once and then loads in full; a failed batch keeps rows and resumes; the queue grows with later batches and stops when the context changes; a download mid-load covers later batches; eviction never drops a list on screen. `tst_titlebar_search.qml` (5 cases: scoped placeholder and filtering, the button, Enter with and without matches, leaving the page, the opt-in fallback and its wait for a complete list, the page's no-match action). Engine: `QueueModel.ExtendContext*`, `LibraryCache.IncrementalSyncRefetchesACopyThatStoppedShort`, `PagesV3.PublicPlaylistSkipsViews…`. `ytm_app_tests`: the settings key.

**Live check (signed in, 2026-11-26).** Mood Swings (427 tracks, library copy synced short at 100): shown at once, "Loading all 427 songs… 200 so far", then all 426 listed tracks (YTM lists one fewer than it counts); "doja" in the title bar found 3 tracks that sit past track 200, and "Search YouTube Music" opened the global results with the query kept. Back to the playlist: instant, complete. Shards (265) complete with the filter. A public 327-track playlist ("Best English Songs of all time 2000-2021"): first 100 then the rest, and "asake" showed the no-match action. The Settings toggle is in General. Screenshots: `local/p7full_*.png`. Playing was not exercised live (it would write to the account's history); the queue growth is covered by the tests.

**Found on the way.** The UI stall watchdog deadlocked the app on its first stall: it suspended the GUI thread inside `malloc` and then allocated itself. `CrashReporter::CaptureThreadStack` now allocates nothing while the thread is suspended (fixed array, `RtlVirtualUnwind`), with a regression test.

## Player bar, Now Playing, queue and mini player (7.1, 7.2, 7.3, 7.13)

```mermaid
flowchart LR
    subgraph Engine
        PC["PlaybackController<br/>snapshot + BufferedRanges"]
        QM["QueueModel<br/>shuffle · repeat · move"]
        API["Engine: RateTrack · GetRelated ·<br/>CreatePlaylist(ids) · SetOutputDevice"]
    end
    subgraph Bridges
        PB["PlayerBridge<br/>optimistic seek + like · mute ·<br/>queue modes · save queue · mini pos"]
        QLM["QueueListModel"]
        RM["RelatedModel (lazy)"]
        AS["AppSettings<br/>playback.output_device (live)"]
    end
    subgraph QML["QML (PlayerUi singleton = view state)"]
        BAR["PlayerBar"]
        NP["NowPlaying<br/>Up next · Lyrics · Related"]
        QP["QueuePanel"]
        MINI["MiniPlayer window"]
    end
    PC -- "PlaybackChanged" --> PB
    QM -- "QueueChanged" --> PB & QLM
    PB --> BAR & NP & MINI
    QLM --> NP & QP
    RM --> NP
    AS --> BAR
    BAR & NP & QP & MINI -- "commands" --> PB
    PB & RM & AS --> API
```

**Components** (`app/qml/player/`): `SeekBar` (Slider with `bufferedRanges`, hover time, one seek per release or key press), `TransportControls` (shuffle, previous, play, next, repeat; `compact` for the mini player), `ArtistLinks` (each artist with a channel id and the album are plain-text links through `PlayerUi`), `QueueList` (drag handle reorder with an insertion line and edge auto-scroll, remove, double-click to play; used by the drawer and Up next), `QueuePanel`, `SaveQueueDialog`, `NowPlaying`, `MiniPlayer`, and the `PlayerUi` singleton.

**Player bar.** Left: art (click = Now Playing), title, linked artists and album, the "via YouTube's player" / "Downloaded" source, dislike and like (filled when set; `PlayerBridge.like`). Centre: transport and time. Right: mute, volume (wheel steps 5 %), output device menu (the AppSettings device list, "System default" first, applied live), queue, mini player, expand. The Loader in `Main.qml` shows the bar while `PlayerBridge.hasTrack`: the old `visible: item.visible` binding could never turn on, because an item's effective visibility is false while its parent is hidden.

**Now Playing** slides up over the sidebar and content (Esc, the chevron or any navigation closes it). The background is the artwork's dark palette tone fading into the theme background (`PaletteExtractor`). The art area is a plain `Item`: a ColumnLayout there was capped at its children's maximum widths, which all followed the art size. Tabs: Up next (the queue plus "Playing from …"), Lyrics (the lyrics view, Phase 8: see below), Related (`RelatedModel`: shelves of cards and tracks, fetched once per track and only while the tab is shown, with skeletons, an empty state and Retry).

**Queue drawer** (right, 380 px): "Playing from <context>" links back to the playlist, album or artist; Clear removes everything after the current track; Save opens `SaveQueueDialog`, which signed out explains that playlists live in the account and offers Sign in. Signed in, the queue's songs (duplicates dropped, at most 5000) become a private playlist in one request.

**Mini player** (`MiniPlayer.qml`): a 380 × 112 frameless `Qt.Tool` window, always on top, with the art, title, artists, compact transport and the seek bar. Drag anywhere to move it (`startSystemMove`); its position persists and is reused only if it's still on a connected screen (else bottom-right of the main window's screen). Back-to-player and close buttons; Space plays or pauses inside it.

**Shortcuts:** Ctrl+Shift+M mini player, Ctrl+Shift+N Now Playing, Ctrl+Shift+Q queue, Esc closes Now Playing or the drawer.

**Also fixed here:** the design `Dialog` had no implicit height (Templates leave it to the style), so dialogs were 0 px tall with the actions drawn above the title (`tst_player.qml` checks the layout).

**Tests:** `ytm_app_tests` (optimistic seek and buffered ranges, rating with revert and signed-out explanation, shuffle/repeat/context and save-queue with dedupe and the signed-out refusal, volume/mute/mini position persistence that keeps other keys, `RelatedModel` laziness and stale-reply handling), `tst_player.qml` (time format, context labels, links and toggles, dialog layout, every surface builds idle), engine `Player.SwitchingTheOutputDeviceMidTrackKeepsPlayingWithoutLosingTime` and `PlaybackController.PublishesBufferedRangesAndForwardsTheOutputDevice`.

**Live check** (screenshots in `local/reference/p7-player/`): the signed-out dev profile could not play (the WebView2 runtime was below the required version), so a local-only build seeded the encrypted cache with a generated tone under the queue's real video ids and the UI was driven by an in-app script with `grabToImage`. Player bar, shuffle/repeat/seek with the signed-out like toast, the device menu (real WASAPI devices), the queue drawer muted, the signed-out save dialog, Now Playing on all three tabs (Related loaded live from YouTube Music) and the mini player on the desktop were all checked. Drag reorder is covered by `QueueListModel` tests, not a live drag.

## Library sync indicator and the library following edits (ADR-0170, ADR-0171)

```mermaid
sequenceDiagram
    participant W as Window (QGuiApplication)
    participant EB as EngineBridge
    participant E as Engine (LibrarySyncScheduler)
    participant LM as LibraryModel · ActionBridge · CollectionStore
    participant Q as Sidebar · LibraryPage
    W->>EB: applicationStateChanged
    EB->>E: SetAppActive(active)
    Note over E: sign-in · switch · first start · periodic · focus · F5
    E-->>EB: LibrarySyncProgress {stage, done, total, trigger}
    EB-->>Q: syncing · syncStatus · syncTrigger
    Note over Q: small ring + "Syncing playlists 4/12" in place of the Playlists caption, ring next to the library's Sync button
    E-->>LM: LibraryUpdated (sync, a mutation's local edit, a targeted refresh)
    LM-->>Q: rows, counts, open playlist pages
    E-->>EB: LibrarySyncProgress {finished, error, trigger}
    alt user-facing trigger failed (manual, sign-in, switch, first start)
        EB-->>Q: toast
    else background (periodic, focus, startup)
        Note over EB: quiet; it runs again later
    end
```

**The indicator.** `EngineBridge.syncing`, `syncStatus` ("Syncing playlists 4/12", "Syncing liked songs…") and `syncTrigger` ("sign-in", "account-switch", "first-start", "startup", "periodic", "focus", "manual"). The sidebar swaps its "Playlists" caption for a 12 px `Spinner` and the status (`sidebarSyncIndicator`, an accessible status item); the library page shows the same ring next to its Sync button, which reads the status and is disabled while a sync runs. Nothing is modal and nothing moves the layout: the caption row keeps its height. A sync already running when QML builds the bridge is picked up from `Engine::IsLibrarySyncing()`. Empty states say what is happening ("Getting your playlists…", "Your library syncs by itself after you sign in") instead of asking for F5. Failures toast only for syncs the user waits on; a manual sync while signed out says "Sign in to sync your library".

**Focus.** `EngineBridge` connects `QGuiApplication::applicationStateChanged` to `Engine::SetAppActive`; the engine decides (5 minutes away, 5 minutes since the last sync, 2 s debounce, off at "Manually").

**Settings.** `library.sync_interval_minutes` goes to the engine (`EngineOptions::LibrarySyncIntervalMinutes` at start, `SetLibrarySyncInterval` live); the old `SettingsBridge` timer is gone, so the periodic sync no longer depends on the Settings singleton existing.

**After a mutation.** The engine edits its library at once, so `LibraryModel` (which now shows the snapshot carried by `LibraryUpdated`), the sidebar's playlists and their counts, the add-to-playlist menu (`ActionBridge.playlists`) and the Songs and Albums tabs change in the same frame as the page's optimistic edit. `CollectionStore::FollowLibrary` keeps open playlist pages in step: a playlist that changed in the library between two snapshots replaces an idle entry's tracks if the copy is whole; an unchanged or short copy never replaces a page.

**Tests:** `ytm_app_tests` `LibraryUpdatesAfterEachMutationsLocalEdit` (create, add, delete, unlike, album removal, then the server's answer, through a real `LibraryCacheManager` and `EventBus`), `SyncIndicatorShowsAutomaticSyncsAndToastsOnlyUserFacingFailures`; `ytm_page_tests` `TheOpenPlaylistFollowsItsLibraryCopyWhenItChanges`.

## Optimistic UI and responsiveness (ADR-0039)

```mermaid
sequenceDiagram
    participant U as User
    participant Q as QML
    participant B as Bridge / model
    participant E as Engine (worker, network)
    U->>Q: click (play, next, like, card, ...)
    Q->>B: invoke
    B-->>Q: new state now (Loading, filled thumb, seed header)
    Note over Q: next frame shows it
    B->>E: request (async)
    alt success
        E-->>B: confirmed state (PostToGui)
        B-->>Q: real values replace the guess
    else failure
        E-->>B: error
        B-->>Q: revert + toast
    end
```

**The rule:** every action shows its result in the next frame; the network catches up. Where the outcome is known (like, subscribe, seek, play/pause, queue edits, add to playlist) the bridge applies it at once and reverts with a toast if the engine refuses. Where it isn't (a stream still resolving, a page still loading) the UI shows what it already knows plus a loading state, never a frozen screen.

| Action | Shown at once | Confirmed / reverted by |
|---|---|---|
| Click a track, Play, next, previous | Player bar title, art, duration; the row highlights; a `Spinner` rings the play button (state `loading`) | The engine's own `Loading` snapshot, published on the caller's thread before `Next()` returns (`PlaybackController`, `docs/engine/QUEUE_AND_RADIO.md`) |
| Play / pause | Icon flips (`PlayerBridge.PendingPlaying`, held up to 10 s while the command waits behind a resolve) | The next snapshot that agrees |
| Seek | Thumb jumps (ADR-0026) | Snapshot within 1.5 s of the target |
| Like / dislike (bar, Now Playing, the current track's menu) | Thumb fills (`PlayerBridge.rate`) | Revert + toast on failure |
| Like from another row's menu | Toast | Error toast on failure |
| Subscribe | Button state (`ArtistPageModel`) | Revert + toast |
| Add to playlist | "Added to …" toast | Error toast on failure (`ActionBridge`) |
| Queue edits | Rows move or vanish (`QueueListModel` on the thread-safe `QueueModel`) | Synchronous |
| Open a card | `PagePlaceholder`: the card's art (same 226 px decode, already cached), title, subtitle and skeleton rows while the page is built asynchronously; `TrackListPage` keeps showing the seed until its header arrives | The page's own models |

**Measuring it.** `UiStallWatchdog` logs every GUI-thread stall over 250 ms with up to 8 stack samples 250 ms apart (Info lines "UI stall sample n"), and logs a stall that lasts over 5 s while it is still going (a hang never "recovers"). Stacks are walked with `RtlVirtualUnwind` while the GUI thread is suspended and symbolized after it resumes (dbghelp could deadlock on a lock the suspended thread held). Numbers and method: `docs/PERFORMANCE.md`.

**What was slow, and what changed:**
- *Playback actions waited for the stream.* The bar changed only after the worker had resolved the stream (1.3 s release, 4.1 s debug when the first track was unplayable), and five quick "next" presses resolved five streams in a row. Now the controller publishes the requested item at once and loads only the newest request.
- *Every track change rebuilt the queue lists.* `QueueListModel` reset itself on every track change, and both queue views (the drawer and Now Playing's Up next) existed hidden from startup, so each change rebuilt their delegates; Now Playing also fetched a palette per track. During the "every album track skipped after 2 s" bug that was most of the GUI thread's time, which is why the whole app froze. Now a track change flips the two `current` rows (`dataChanged`, no reset), and Now Playing and the drawer are built on first open (`Loader`, kept afterwards; their surface colour slides in at once).
- *Rows compared `PlayerBridge.track.videoId`*, which converts the whole track map to a JS object in every delegate on each change. They now read `PlayerBridge.videoId`.
- *Pages are built asynchronously* (`Loader.asynchronous` on the routed content) with `PagePlaceholder` on top until ready.
- *A crash:* hovering the maximise button crashed the app (`WindowChrome` wrote through the null result pointer Qt passes for queued messages). `ytm_shell_tests` covers it.

**Tests:** `PlaybackController.NextShowsTheNewTrackAsLoadingBeforeItsStreamResolves`, `RapidNextsResolveOnlyTheNewestTrack`, `StopCancelsAQueuedLoad`; `ytm_app_tests` `PlayerBridgeTogglesPlayPauseOptimistically`, `QueueModelTrackChangesTouchOnlyTwoRows`; `ytm_shell_tests` `WindowChromeHandlesQueuedMessagesWithoutAResult`; `tst_router.qml` (cards carry their header into the route, placeholder states).

## Cached pages and animated refreshes (UI polish 2026-11-28, ADR-0180 to ADR-0182)

```mermaid
sequenceDiagram
    participant U as User
    participant P as ShelfPage (QML)
    participant M as ShelfPageModel
    participant S as Session copy (memory)
    participant C as Engine PageCache (per identity, disk)
    participant E as Engine Browse (RateLimiter)
    U->>P: back to Home
    P->>M: browseId = FEmusic_home
    M->>C: GetCachedPage(home)
    C-->>M: first page + SavedAtMs
    M->>S: copy saved with the same stamp?
    alt this session saw it
        S-->>M: every shelf (continuations too) + scroll
    else after a restart, or another identity
        Note over M: the engine's first page
    end
    M-->>P: rows in the same call (no skeleton, no spinner)
    Note over P: scroll restored when going back
    alt copy younger than 3 minutes
        Note over M: no request (rule 6)
    else stale
        M->>E: Browse(home) in the background
        E->>C: Put(home, page) (atomic, epoch-checked)
        E-->>M: fresh first page
        M->>M: ListDiff: shelves by title + More, cards by target, tracks by video id
        M-->>P: removes, moves, inserts, dataChanged (never a reset)
        Note over P: shelves and cards fade in or out, the rest slide (Theme.motion.list)
    end
```

![Animated: Home opens from its cached copy; when the refresh arrives one shelf fades out, one slides up, a new one fades in while the rest slide down, and inside a shelf one card leaves and one arrives](../diagrams/cached-page-refresh.svg)

**What opens without loading.** Home, Explore, moods, charts and every browse/"See all" page (this session's copy, else the engine's per-identity page cache: `cache/pages<suffix>.json`, ADR-0181); playlists and albums opened this session (`CollectionStore`) and every synced playlist (the library snapshot); albums opened in an earlier session (the engine's `cache/details<suffix>.json`, ADR-0211); the library page; artists opened this session or an earlier one (the same file). Skeletons show only for a page never seen as this identity; `PagePlaceholder` asks `PageCacheInfo.isCached(route)` and drops its skeleton for a cached route.

**Albums and artists from disk (ADR-0211).**

```mermaid
sequenceDiagram
    participant P as Album / artist page
    participant M as CollectionStore / ArtistPageModel
    participant D as Engine DetailPageCache (disk)
    participant E as GetAlbum / GetArtist (RateLimiter)
    P->>M: open (browseId / channelId)
    M->>M: this session's copy?
    alt no
        M->>D: GetCachedAlbum / GetCachedArtist
        D-->>M: value + SavedAtMs
    end
    M-->>P: rows in the same call (Origin "disk": no skeleton)
    alt younger than 3 minutes
        Note over M: no request
    else stale
        M->>E: one request in the background
        E->>D: Put (atomic, epoch-checked)
        E-->>M: fresh page
        M-->>P: keyed diff (tracks, shelves), artwork URLs kept when the same picture
    end
```

`CollectionStore`'s library lookup asks the engine for an album it doesn't hold (`Origin` "disk", complete, `FetchedAtMs` its stamp) and skips the refresh while it is younger than `DiskFreshForMs`; a stale copy goes through the usual refresh (one first request, unchanged lists keep their rows, changed ones swap in as a diff). `ArtistPageModel` takes this session's copy first, then `Engine::GetCachedArtist`; `ArtistPageModel::HasCached` tells `PageCacheInfo` (so `PagePlaceholder` drops the skeleton for an artist route too).

**When it refreshes.** A copy younger than `ShelfPageModel::DefaultFreshForMs` (3 minutes) is shown as is. An older one is shown at once and fetched again once in the background through the engine; Retry and F5 always fetch. A failed background refresh keeps the copy and says nothing (the log has it). Playlists keep their own rule (one first-batch request at most every 30 s, ADR-0037), and the library follows the engine's syncs (ADR-0170).

**Continuations.** The disk cache holds first pages only (tokens expire, and a refresh re-reads page one). This session's copy holds every loaded shelf; a refresh keeps the shelves that came from continuations below the new first page, with the chain they came from, so the page never shrinks under the reader, and later continuations skip shelves already shown.

**The diff (ADR-0180).** `ListDiff::Compute` (engine, header-only, unit-tested) plans removal runs, moves of the rows outside a longest increasing subsequence, and insertion runs; duplicates (the same song twice in a playlist) match by occurrence. Models apply it as `beginRemoveRows` / `beginMoveRows` / `beginInsertRows` plus `dataChanged` for rows whose content changed:

| Model | Keys | Diffed when | Reset when |
|---|---|---|---|
| `ShelfPageModel` shelves | title + "More" target | a refresh, a session copy over a shown page | first fill, search |
| shelf `items` (child model per shelf, rows `{key, entry}`) | card kind + target id + params; tracks by video id | the shelf stays | the shelf is new |
| `CollectionPageModel` | `setVideoId`, else video id | store reset: refresh swap, owner edit, library follow | first fill, another list, filter typing |
| `LibraryModel` | what the row opens | `LibraryUpdated` | section, filter or sort change |
| `ArtistPageModel` shelves | title + "More" target | a refresh of a shown artist | first fill |
| `QueueListModel` | queue item id | every edit (ADR-0153) | more than 32 steps (a shuffle) |

**Drag reordering an owned playlist (ADR-0212).**

```mermaid
stateDiagram-v2
    [*] --> Idle
    Idle --> Dragging: press on a row's handle (edit mode, owned, no filter)
    Dragging --> Dragging: pointer moves (rows slide aside, ghost follows; model untouched)
    Dragging --> Idle: release in place / cancel
    Dragging --> Committed: release elsewhere: CollectionPageModel.move(from, to)
    Committed --> Sent: store edited at once (no slide: the rows already show it)
    Sent --> Idle: engine EditPlaylist(MoveBefore by setVideoId) succeeds
    Sent --> RolledBack: it fails and nothing else is in flight
    RolledBack --> Idle: the track slides back (a diff move), toast says why
    Sent --> Reloaded: it fails with other edits in flight
    Reloaded --> Idle: the list is fetched again
```

In edit mode each row of an owned playlist gets a drag handle (the queue's `DragReorder`, ADR-0153): the model isn't touched while dragging, the rows make room, a ghost follows the pointer and the drop commits one `move(from, to)`. The store changes at once (`NotifyReset`, which the page applies as a keyed diff, ADR-0180, so the row is moved, not rebuilt), and one `MoveBefore` edit goes through `Engine::EditPlaylist` (one InnerTube request through the RateLimiter, rule 6). If the edit fails, `MoveBack` puts the track back where it was by its `setVideoId` (another diff move: it slides back) and a toast says why; if other edits are still unanswered the page reloads instead, since the server's order is then unknown. The arrows stay for the keyboard; a typed filter turns reordering off.

**No jitter (ADR-0188).** Three things made pages twitch even with the diffs in place, found by grabbing frames (`ytm_page_frame_tests`):

```mermaid
flowchart LR
    subgraph Before
        B1["Loader parents the page<br/>while it incubates"] --> B2["half-built page on screen<br/>for 60-80 frames"]
        B3["refresh: thumbnail URL<br/>re-signed (sqp, rs)"] --> B4["dataChanged, Image reload<br/>skeleton flash, re-download"]
        B5["Qt pixmap cache: 2 MB<br/>of unused images"] --> B6["back to Home: every card<br/>through the provider again"]
    end
    subgraph After
        A1["content Loader visible<br/>only at Loader.Ready"] --> A2["first frame = final layout<br/>at the restored scroll"]
        A3["KeepShownArtwork:<br/>same *.ytimg.com path keeps<br/>the shown URL"] --> A4["identical refresh:<br/>no signal, no pixel"]
        A5["ArtMemory 64 MB +<br/>image://thumbmem/ (sync)"] --> A6["remembered art<br/>on the first frame"]
    end
```

- **Hidden until complete.** `QQuickLoaderPrivate::setInitialState` parents an asynchronously built page before it is finished, so Main.qml's content Loader is `visible: status === Loader.Ready` (PagePlaceholder covers the frames before). A page's first frame is its final layout, at its restored scroll position, then the page transition.
- **Stable artwork URLs.** YouTube re-signs i.ytimg.com thumbnails on every fetch. A refresh keeps the URL already shown for the same card or song when it is the same picture (`ShelfPageModel::SameArtwork`: same host and path on `*.ytimg.com`), so an identical refresh compares equal and emits nothing.
- **Everywhere, and on disk too (ADR-0213).** The rule (`ArtworkIdentity::Same`, engine) also covers Google's image hosts (`*.googleusercontent.com`, `*.ggpht.com`: the same path once the `=w…-h…`/`=s…` size option is ignored, other options such as a crop must match). Collection pages keep the header cover, the "More" shelves' art and the songs' pictures across a refresh, a staged swap and a library follow; artist pages keep the header picture and their shelves'. The engine stores a refresh in its page caches with the URLs it stored before when they are the same picture (a signed i.ytimg.com URL only while `ThumbnailCache::Holds` it, since its signature may expire), so the disk thumbnail cache, keyed by the full URL, hits on the next start and nothing is downloaded or redrawn.

```mermaid
flowchart LR
    R["refresh: same picture,<br/>new signature or size"] --> S{"ArtworkIdentity::Same?"}
    S -- no --> N["new URL: a real change loads"]
    S -- yes --> UI["page keeps the shown URL<br/>(no signal, no reload)"]
    S -- yes --> D{"stored URL usable?<br/>(ytimg: ThumbnailCache::Holds)"}
    D -- yes --> K["page cache keeps the stored URL<br/>→ next start: disk thumbnail hit"]
    D -- no --> F["store the fresh URL"]
```
- **Remembered artwork.** `ArtMemory` keeps decoded artwork for the session (64 MB, least recently used out) and `image://thumbmem/` serves it synchronously: `Artwork` asks `EngineBridge.artSource()` and falls back to `image://thumb/` on a miss. New artwork for the same item (`Artwork.identity`: a card's target, a song's video id) keeps the old picture until the new one is in; a reused delegate never shows the previous card's picture.

**Motion.** Every list a refresh can change has `add` (fade in, scale from 0.94 to 0.98), `remove` (fade out), `displaced` and `move` (slide) transitions on `Theme.motion.list`; with animation off the token is 0 and the change is instant. Displaced also animates opacity and scale back to 1, so an interrupted add never leaves a card half faded. Content that changed in place (a title, a thumbnail) just updates (`dataChanged`). Rows inserted or removed above the viewport don't move what is on screen: ListView keeps its visible items and moves its origin. A Home chip that loads a page never seen dims the shelves it will replace until the new ones arrive. `TrackShelf` is a GridView flowing top to bottom (columns of four), so a song inside Quick picks moves on its own.

**Tests.** Engine `ListDiff.*` (12: inserts, removals, one-move rotations, swap, duplicates, empty to full and back, mixed, 400 random edit rounds, the step bound, 5,000 rows timed) and `PageCache.*` (8: round trip, identity separation, a reply from before a switch, corrupt/foreign/oversize files, bounds, clear on sign-out, memory only, cold-start timing). `ytm_page_tests`: a cached Home shown in the same call and refreshed as a diff (shelf and card models checked with `QAbstractItemModelTester`), a fresh copy asks nothing, a never-seen page shows skeletons, the session copy keeps continuations and the scroll position and is dropped for another identity's stamp, a playlist refresh with duplicates and an owner removal without a reset, a library sync as a diff, and the timing of opening a 14-shelf Home. `tst_cached_pages.qml`: every refreshable list has its transitions, motion off makes them instant, a cached route shows no skeleton, a carousel follows its item model, rows inserted above the viewport leave the screen still. `ytm_app_tests` `ApplyRowsProducesTheSmallestChange` (ADR-0153) runs on the new planner.

`ytm_page_frame_tests` (ADR-0188) renders a real ShelfPage in a window through an asynchronous Loader like Main.qml's, with a fake artwork provider that answers after 40 ms, and compares consecutive frames with motion off: nothing of the page shows before it is complete; an identical refresh (with re-signed thumbnail URLs) changes no pixel and requests no artwork; a page opened again is complete on its first frame, at its scroll position, with no request for artwork seen before; a real refresh loads only the two changed pictures. `ytm_page_tests` `AnIdenticalRefreshEmitsNothing` checks the models (no reset, insert, remove, move or dataChanged on the shelves or any shelf's items) and `SameArtworkIgnoresOnlyTheSignatureOfYtimgUrls` the URL rule.

**Measured** (debug build, `docs/PERFORMANCE.md` "Cached pages" and "Cached pages: frames"): see there.

## Accessibility (9.8, ADR-0057)

```mermaid
flowchart LR
    subgraph IN["input"]
        K["Tab / arrows / Home / End / F6"] --> EF["A11y event filter"]
        M["mouse / touch press"] --> EF
        WM["WM_SETTINGCHANGE<br/>WM_SYSCOLORCHANGE"] --> NF["A11y native filter"]
    end
    EF -->|"keyboardNavigation"| FR["FocusRing<br/>shown && keyboardNavigation"]
    NF --> Q["QuerySystemAccessibility<br/>SPI_GETCLIENTAREAANIMATION<br/>SPI_GETHIGHCONTRAST + GetSysColor"]
    Q -->|"SetSystemOverrides"| TH["Theme<br/>motion.* = 0<br/>colours = system colours"]
    TH --> ALL["every component<br/>(they only read Theme)"]
    subgraph SHELL["Main.qml"]
        AF["activeFocusItem changed"] -->|"keyboard"| EV["A11y.ensureVisible<br/>scrolls every Flickable"]
        SP["Space shortcut"] -->|"unless A11y.handlesSpace(focus)"| PB["play / pause"]
        F6["F6 / Shift+F6"] --> RG["title bar > sidebar > page > player bar"]
    end
```

**Keyboard model.**

| Where | Keys |
|---|---|
| Everywhere | Tab / Shift+Tab move in reading order (title bar, sidebar, page, player bar, queue drawer when open). F6 / Shift+F6 jump between those regions. Esc backs out: share editor, then full-screen lyrics, then Now Playing, then the queue; in a field it clears; in a dialog or menu it closes. |
| Buttons, chips, switches, nav entries, cards, rows | Enter or Space activates (Qt Quick maps only Space on Windows; our components add Enter/Return). Menu key or Shift+F10 opens a row's or card's menu. |
| Lists and grids | One Tab stop each (roving focus): shelves (Left/Right, Home/End), card grids (all arrows), the library and search song lists, the playlist/album track list and the sidebar playlists (Up/Down). Rows in plain Repeaters (song shelves, history, Now Playing's related) stay Tab stops and also step with Up/Down. |
| Queue | Up/Down step, Enter plays, Ctrl+Up / Ctrl+Down move the row, Delete removes it. |
| Lyrics | The list is one Tab stop; Up/Down pick a line, Enter seeks there (in share mode Enter selects, Shift+Enter fills up to the line). F11 toggles full-screen lyrics while Now Playing is open; in full screen Tab stays inside the card and the compact player. |
| Settings | Every control is named after its row's title (the note becomes its description). Shortcut fields record only after Enter, Space or a click, so Tab never gets trapped (WCAG 2.1.2); Esc cancels recording. |

**Focus rings.** `FocusRing { shown: control.activeFocus }` draws in `Theme.focus` only while `A11y.keyboardNavigation` is true: Tab or an arrow key turns it on, any mouse or touch press turns it off (the `:focus-visible` rule). Rows and cards also reveal their "more" button for keyboard focus. Keyboard focus that lands off-screen scrolls into view in every enclosing list or page (`A11y.ensureVisible`).

**Names.** Every interactive control has `Accessible.name`: text buttons their text, icon-only buttons their tooltip, rows "title, artists" (plus availability), cards "title, subtitle", lists their heading, links (artists, album, queue context) their text with `Accessible.Link` and a press action, and landmarks (`Navigation`, `Player`, `Lyrics`). Controls whose label sits outside them take `accessibleName` (Select, Toggle, Slider, TextField).

**Windows settings.** `A11y` reads "Animation effects" and contrast themes at start and again on `WM_SETTINGCHANGE` / `WM_SYSCOLORCHANGE`, and pushes them into `Theme.SetSystemOverrides`: every `Theme.motion.*` becomes 0 (the infinite animations, skeleton shimmer, spinner, lyrics backdrop, already stop at 0) and every colour token maps to a system colour (window, window text, highlight, gray text, hot-light). Loading or exporting a theme keeps the theme's own values; turning the setting off restores them.

**Verified** (2026-11-26, `local/a11y/`): a UI Automation dump of the running app (signed out, throwaway `YTM_DESKTOP_HOME`, keys posted to the app's own window) found 44 keyboard-focusable elements on Home and 0 without a name; Tab walks title bar, sidebar, mood chips and shelf rows; on Settings it reaches all 31 controls, all named, through to "Save diagnostic bundle". Screenshots of the focus ring: `tab-07.png` (sidebar), `tab-23.png` (shelf row with its menu button), `settings-tab18.png` (a switch, page scrolled to it). Test: `tst_accessibility.qml`.

## Lyrics view and share cards (Phase 8 UI, ADR-0044 to ADR-0046)

```mermaid
flowchart TB
    subgraph NP["NowPlaying"]
        LM["LyricsModel<br/>videoId · playing · active"]
        TAB["Lyrics tab: Loader → LyricsView (side panel)"]
        SP["SharePanel → ShareCard<br/>(over the layer while full screen)"]
    end
    subgraph WIN["window content item (z 9)"]
        FS["FullScreenLyrics: background · morphing card → LyricsView · FullScreenPlayer"]
    end
    NP -- "parented on first use" --> WIN
    LM --> TAB & FS
    LM -- "snapshot on open: lines, track, palette" --> SP
    SP --> SCR["ShareCardRenderer<br/>fit · 3× grab · save · copy · share"]
    LM --> BE["LyricsBackend (MakeEngineLyricsBackend)"]
    BE --> ENG["Engine"]
    PU["PlayerUi: lyricsFullScreen · lyricsImmersive · lyricsShareOpen"] --> FS & SP
    PU -- "lyricsImmersive" --> BARS["TitleBar · PlayerBar hidden,<br/>Now Playing disabled"]
```

- **Full-screen lyrics (UI polish, ADR-0177):** the side panel morphs into a centred acrylic card over the full-screen background, the window goes really full screen, the title bar and player bar hide, and `FullScreenPlayer` (a slim floating bar that fades out while the pointer rests) replaces the player bar. Details and the state diagram in `docs/engine/LYRICS.md` "Full-screen lyrics card". The layer is parented to the window's content item from Now Playing, so `Main.qml` is untouched; TitleBar and PlayerBar read `PlayerUi.lyricsImmersive` themselves; `WindowChrome` answers HTCLIENT in full screen.
- **Share editor (ADR-0178, ADR-0179):** the mark is a choice (Off / Text / Icon / Both); the editor works from a snapshot taken when it opens; closing it ends the share flow. The selection is one contiguous block (ADR-0183). "Story background" (ADR-0189, on by default) puts 1:1 and 4:5 cards on a 9:16 backdrop in their style for story posts; details and the layer diagram in `docs/engine/LYRICS.md` "Share cards as built".
- **Background switch (ADR-0189):** the compact player has the same visualizer / cover art toggle as Now Playing (`BackgroundToggle`, see "Visualizer background").

- One `LyricsModel` per Now Playing serves the side panel, full screen and the share editor; it fetches only while lyrics are on screen. `LyricsView` and `ShareCard` load through `SkinManager.componentUrl` (skin components).
- Esc closes, innermost first: the share editor, full screen, then Now Playing (`Main.qml`'s shortcut).
- New settings key `lyrics.font_size` (small/medium/large, the view's text-size button). New icons: remove, fullscreen, fullscreen-exit, text-size, image, copy, select.
- `pragma ComponentBehavior: Bound` in the lyrics files and NowPlaying (delegates reach outer ids without qmllint `unqualified` warnings). No `Qt.` global functions in the new QML (they fail in this static module): `Binding` elements, a zero-interval `Timer`, hex colours.
- **Found on the way:** a Loader sized to its item (`width: item.width`) resized the card back and broke the tall layout (the Loader now has no size); the shared `SegmentedControl`'s highlight is placed only while its row is laid out, so the overflow choice (shown late) uses Chips.
- **Verified:** screenshots of the real view and editor on a fixture document (`local/p8-lyrics/`), frame timing in `docs/PERFORMANCE.md`, the app started clean with the new module. Not exercised live: real lyrics from the engine (the adapter gives plain lyrics; the synced path is tested with fixtures), the share sheet opening (needs an interactive session).

## Assistant and Liner Notes pages (13.7, 13.8, ADR-0122 to ADR-0126)

```mermaid
flowchart LR
    subgraph QML
        AP["AssistantPage.qml<br/>setup + chat"]
        LP["LinerNotesPage.qml<br/>card strip, year picker"]
        LC["LinerNotesCard.qml<br/>360 x 640, plain text"]
    end
    AP <--> AB["Assistant (singleton)<br/>AssistantBridge"]
    AB <--> AS["Engine::Assistant()<br/>AssistantService"]
    LP --> LM["LinerNotesModel"]
    LM --> E["Engine::GetLinerNotes /<br/>NarrateLinerNotes"]
    LP --> LC
    LP --> SCR["ShareCardRenderer<br/>(Phase 8)"]
```

Sidebar entries **Liner Notes** (`linerNotes`) and **Assistant** (`assistant`).

**Assistant page.** Left: the master switch (off by default), "Only models on this computer", the provider picker, address and model fields (a custom address shows a warning), the API key field (password echo, write-only: `saveKey` clears it, then only "stored" is shown), the consent dialog with the engine's disclosure text and a separate **Withdraw consent** button (Esc never withdraws), and the spend meter. Right: the transcript and composer; **Stop** cancels a running answer. Rendering rules:
- message bubbles and the streaming answer use `Text.StyledText` **only** with `Assistant`'s SafeMarkdown output (escaped by us; no `<img>`; hrefs are `link:N`); every other text on the page is `PlainText`
- `onLinkActivated` resolves `link:N` with `Assistant.linkTarget()` and opens a dialog showing the full URL; `Assistant.openLink()` checks it again and ExternalUrlGuard checks it a third time
- the page shows that app tools are not attached while `Assistant.toolsAttached` is false (the shared ToolRegistry is the `Ai` singleton's, attached by `AssistantBridge::create`)

**Liner Notes page.** A horizontal, snapping `ListView` of `LinerNotesCard`s for one year (arrows change the year). The current card is full size and plays its entrance (content slides and fades in, list items stagger, a groove ring turns); neighbours are scaled to 92 %. Everything respects `A11y.reducedMotion`. **Save image**, **Copy image** and **Share…** hand the current card to `ShareCardRenderer` (3× grab: 1080 × 1920). **Add a few words from the assistant** appears only when the assistant is on and adds a plain-text narrative card before the outro. All card text is `Text.PlainText`.

**Tests.** `ytm_assistant_ui_tests`: the bridge against a real `AssistantService` and a fake provider on 127.0.0.1 (no key in what QML sees, escaped user text, no `<img>`, `link:N` resolution, `openLink` refusals), the Liner Notes model, and the card layout measured from item sizes without rendering (the dev box is often locked, so no window is exposed). The 3× export renders only when a window can be exposed and skips otherwise.
## AI and MCP (13.5, 13.6, 13.9, ADR-0113)

```mermaid
flowchart LR
    G["ConsentGate / McpService<br/>(engine, worker threads)"] -->|"presenter → PostToGui"| AI["AiBridge (QML: Ai)"]
    AI --> CD["ConsentDialog.qml<br/>Deny focused, Allow after 700 ms"]
    AI --> PD["PairingDialog.qml<br/>verified program + signer"]
    AI --> PAGE["AiPage.qml (route 'ai')<br/>switches, clients, activity + undo,<br/>grants, setup snippets"]
    AI -->|attentionNeeded| D["Desktop.showNotice<br/>(tray, no action)"]
    S["Settings > AI → Open"] --> PAGE
```

- **`Ai` singleton** (`app/*/Bridge/AiBridge`): owns the ToolRegistry, ConsentGate, AiActivityLog, MusicToolset (over `EngineToolHost`), StatsService (reopened on `IdentityChanged`) and McpService on its own 2-thread TaskPool. `AiBridge::Shared()` gives the built-in assistant the same registry, gate and log.
- **Dialogs** (`app/qml/ai/`): `ConsentDialog` binds `Ai.consent` (client, summary, tracks, before/after, replace and Jam warnings, grant offer) and `PairingDialog` binds `Ai.pairing` (display name, full image path, signer). Both open and close imperatively, put focus on Deny, map Enter and Esc to Deny, and enable Allow only when `Ai.allowUnlocked`. All text is `Label`/PlainText.
- **AI page** (`AiPage.qml`, route `ai`, linked from Settings): master switch `ai.mcp_enabled` (default off), "AI sessions don't train my recommendations" (`ai.no_training`, default on), "leave AI plays out of my stats" and "share playlist names" (both off), security alert banner, paired apps with an Allow switch and Forget, session grants, activity (newest first, Undo on undoable rows), "Disconnect all AI", and the three setup snippets with Copy.
- **Background requests:** `Ai.attentionNeeded` → Main.qml shows a tray notice when the window isn't active; clicking the tray brings the window up. A notice never approves.
- **Tests:** `ytm_ai_tests` (QtTest) drives the dialogs through the bridge: the app-computed fields, the 700 ms lock, Deny, grants, the replace-never-grantable rule, the activity list and the snippets (the dev display may be asleep, so the QML isn't rendered there).
## The Jam (10.7, ADR-0076)

```mermaid
flowchart TB
    subgraph QML["app/qml/jam"]
        PAGE["JamPage<br/>lobby: start / join (prefilled by a deep link)<br/>room: share link, now playing, host transport,<br/>reactions bar, Up next (added by), People (host badge)"]
        PILL["JamPill<br/>Resyncing / Reconnecting / You're the host /<br/>Basic sync (backup player)"]
        CHAT["JamChatDrawer<br/>plain text, rate-limited send"]
        FLOAT["JamReactionLayer<br/>floating emoji, at most 24"]
    end
    MENU["TrackMenu: Add to Jam"] --> JB
    BTN["JamButton<br/>player bar + full-screen player:<br/>start / copy link / open / leave"] --> JB
    BTN -. "Open Jam" .-> PAGE
    SIDE["Sidebar: Jam / Jam (live)"] --> PAGE
    LINK["unrecorded://jam/token<br/>(WindowsIntegration)"] -- "openRoute('jam', {joinToken})" --> PAGE
    PAGE & CHAT & FLOAT & PILL --> JB["JamBridge (singleton Jam)"]
    JB -- "commands" --> ENG["Engine::Jam() (JamClient)"]
    ENG -- "JamChanged / JamChat / JamReactions / JamNoticeRaised<br/>(PostToGui)" --> JB
    JB -- "toast" --> TOAST["Main.qml ToastHost"]
    SET["Settings: Jam server URL<br/>(empty by default)"] -. "read on start / join" .-> JB
```

**`Jam` (JamBridge, `app/Public/Bridge/JamBridge.h`):**
- **Properties:**
  - `active`, `connection`, `isHost`
  - `roomName`, `shareLink`
  - `participants`: host first, each `{id, name, avatar, channelId, isHost, isSelf}`
  - `nowPlaying`, `queue`: rows carry `addedBy`, the adder's claimed name, or "Someone who left"
  - `chat`
  - `syncState`, `driftMs`, `resyncing`, `unavailableHere`, `hardSeekOnly`
  - `endReason`, `reactionSet`, `chatMaxChars`
- **Commands:**
  - anyone: `start`, `join`, `leave`, `addTracks`, `sendChat`, `react`, `copyLink`
  - host only: `play`, `pause`, `skip`, `removeItem`, `kick`, `transferHost`, `rotateLink`
- **Signals:** `changed`, `chatChanged`, `reaction(emoji, count)`, `toast(message)`.
- **Engine and server:** it resolves the server from `jam.server` at each start or join: Auto measures both built-in servers' `/meta` once and uses the faster, a join tries every built-in server (a link doesn't say which one holds the room), and Custom uses `jam.server_url` (ADR-0186).
- **Helper:** `validateJoinInput` validates the join field live.

**Rules:**
- **Plain text:** everything a participant typed renders as `Text.PlainText` (`Label`, or explicit on raw `Text`). `AppBridgeTests::JamQmlUsesPlainTextOnly` fails on rich text or `onLinkActivated` in `qml/jam`.
- **Claims:** names, avatars and channel ids are labelled as what each person says about themselves. Avatars go through `Artwork`, the image provider with its host allowlist.
- **Deep links:** a deep link only fills in the join field and shows a warning; joining is the user's click.
- **No default server:** without a server, the page explains why one is needed and links to Settings.
- **The room drives playback (ADR-0073):** the host uses the transport on the Jam page. The player bar still shows the track, but its buttons aren't routed to the room yet.
- **Notices:** they toast on any page (a `Connections` on `Jam` in Main.qml).
- **Jam button in the player (2026-11-28):** `jam/JamButton.qml` sits in the player bar and in the full-screen lyrics player, and lights up while you're in a Jam. Its panel (dark acrylic, above the button) starts a room with an optional name and "Begin with this song" (the playing song is captured at Start and added once the room is live and we host it; the Jam player loads it from the top), or, in a room, shows the room, how many are listening, Copy link, Open Jam (closes Now Playing / full screen and routes to the page) and Leave. Without a server it links to Settings. The full-screen player stays shown while the panel is open (`interacting`).

**Tests:**
- `AppBridgeTests::JamJoinInputValidation` and `JamBridgeMapsTheRoom`, which uses a snapshot and no engine.
- `tst_jam.qml`: `test_playerJamButtonOpensTheStartPanel` (opening the panel starts nothing), `test_fullScreenPlayerHasTheJamButton`.
- `tst_jam.qml`:
  - the lobby renders;
  - a deep link fills in the join field but never joins;
  - the join field validates;
  - the reaction cap holds.

**Exercised in the running app** (2026-11-27) against a local server, with `ytm-cli jam-client` as the host:
- `--url unrecorded://jam/…` opened the prefilled page.
- Join (invoked through UI Automation) showed the room: queue with "added by", people with the host badge, and the chat backfill.
- Reactions sent from the app reached the CLI host.
- Leave removed the participant.

**Open:**
- Route the player bar's transport to the room when `Jam.isHost`.
- Reorder the room queue by drag (`MoveInQueue` exists in the engine).
- Show a key fingerprint beside names, the JAM_PROTOCOL.md open question.

## Unrecorded Connect (plan 10.10.5, ADR-0205)

```mermaid
flowchart TB
    BTN["devices button<br/>(player bar, full-screen player)"] --> PANEL["ConnectPanel<br/>devices, Play here / Play there,<br/>small controls, remove, Leave"]
    PANEL --> PAIR["PairingView<br/>code + QR, check code, approve"]
    BAR["PlayingOnBar<br/>'Playing on Living room PC' + Play here"] --- PB["PlayerBar in remote mode:<br/>remote track, live position,<br/>transport, seek and volume act there"]
    C["Connect (ConnectBridge)"] --> BTN
    C --> BAR
```

- **`Connect` singleton** (`app/*/Bridge/ConnectBridge`): `hasGroup`, `connection`, `devices` (rows with name, type, can-play, active, state, track, position, volume), `activeDeviceId`, `remoteActive` + `remoteDevice` + `remotePositionMs` (ticks every 500 ms while the remote plays), `pairing` (stage, code, QR rows, expiry, check code, peer, message), `transfer`, `serverLabel`, `remoteUrl`. Commands queue to `Engine::Connect()`. It starts the group's connection when created (the player bar creates it at startup) and sends nothing if the device has no group. `simulateForTest(map)` drives it in QML tests.
- **Devices button** (`qml/connect/ConnectButton.qml`) next to the output device and the Jam button, lit while another device plays; the panel opens above it.
- **Remote mode** (ADR-0205, the user's request): while another device plays, the player bar shows that device's track, artwork and extrapolated position under the accent "Playing on <device>" strip, even right after start-up with a restored local song; `TransportControls` and `SeekBar` act on that device (shared with Now Playing and the mini player, so they follow too); the volume slider sets that device's volume; like buttons hide. "Play here" moves the music to this computer. Shuffle and repeat stay with the playing device (shown disabled).
- **Pairing UI**: "Add a device" shows the code and a QR (`QrView`, dark on white for scanners, the only colour literals) with a countdown; when someone types it, both devices show the 6-digit check code and this one approves or declines. "Join with a code" (validated as you type) pairs this computer into another's group.
- **Volume both ways**: a remote's volume request arrives as `Connect.volumeRequested` and is applied to `PlayerBridge`; local volume changes go out in presence.
- Names and titles from other devices are plain text (`Label` is PlainText); artwork loads through the image provider's host allowlist.
- **Live check (2026-11-28, signed out, temp home, local server):** the dev app started in a group where a `ytm-cli connect-client` device was playing; the player bar came up with "Playing on Living-room-PC", the remote track and its running position (`shots/app-playing-on-remote.png`; it found that the bar's Loader hid it with nothing local, fixed), and the app's pause button paused the CLI device (`shots/live-app-remote-control-cli.log`).
- Tests: `tests/qml/tst_connect.qml` (6 tests; screenshots in `D:\ytm-builds\phase-10-connect\shots` when that folder exists).

## Design language and motion (UI polish, 2026-11-27, ADR-0150 to ADR-0153)

```mermaid
flowchart LR
    subgraph IN["inputs"]
        TH["theme JSON<br/>motion.* · material.* ·<br/>acrylic · hairline · shadow"]
        US["Settings > Motion and layout<br/>ui.motion.speed · ui.motion.enabled"]
        WIN["Windows 'Animation effects'<br/>(A11y, WM_SETTINGCHANGE)"]
    end
    TH --> T["Theme (C++)"]
    US -->|"SetUserMotion(scale, on)"| T
    WIN -->|"SetSystemOverrides"| T
    T -->|"motion.x = theme value × speed,<br/>0 when off"| Q["every QML Behavior,<br/>Transition and Animator"]
    T -->|"Surface: acrylicRaised + hairline<br/>+ shadow (elevated only)"| S["menus · dialogs ·<br/>tooltips · toasts · ghost"]
    Q --> P["page push/pop · panels · lists ·<br/>sidebar width · drag · hover/press ·<br/>like pop · play/pause morph · seek"]
```

**The language.** Clarity first: a clear type hierarchy (bold, slightly tighter display and headline titles; quiet captions), generous spacing from the `spacing` tokens, and depth from layered surfaces rather than borders: floating surfaces use the translucent raised material with a 1 px hairline and a soft shadow, edges between regions are hairlines. Controls respond to touch at once (a dip on press, a fade on hover). What we take from Apple is the clarity and the restraint; what we don't take is the extra steps and the slow animations: nothing moved behind an extra click, and every animation is short and can be interrupted. Our own design: no Apple assets or fonts (the system UI font, ADR-0019), no YouTube logos.

**Motion tokens** (`Theme.motion.*`, ms at Normal speed; themes may override each within its range):

| Token | Default | Range | Used for |
|---|---|---|---|
| `fast` | 120 | 0–1000 | hover and press feedback, colour changes, label fades, menu fade, glyph swap out |
| `normal` | 200 | 0–2000 | toggles, segmented control, tab underline, menu scale-in, dialogs, toasts, the player bar's track change, glyph swap in, tab fade |
| `slow` | 320 | 0–4000 | large one-off changes (Now Playing art settling on pause), lyrics auto-scroll (×2) |
| `page` | 220 | 0–1000 | page push/pop: fade + 24 px slide from the side the page came from |
| `panel` | 260 | 0–1000 | Now Playing slide, queue drawer slide, sidebar width |
| `list` | 180 | 0–1000 | list add/remove/displaced/move transitions, drag make-room, drop settle |
| `shimmer` | 1300 | 0–6000 | one skeleton sweep |
| `spinner` | 900 | 0–4000 | one spinner turn |
| `ambient` | 48000 | 0–120000 | one lyrics-backdrop drift loop |
| `splash` | 1200 | 0–3000 | the startup animation (half on a warm start) |

**Speed and off.** Settings > Motion and layout has an **Animations** switch and **Animation speed** (Fast ×0.6, Normal ×1, Relaxed ×1.5). `Theme.motion` returns the scaled values, or 0 for every token when the switch is off or Windows "Animation effects" is off (the switch's label says so). `Theme.animationsEnabled` and `Theme.motionScale` are readable too. A component with a loop checks `Theme.motion.x > 0`; the startup animation isn't created at 0. Rule: **no duration literal in QML** (`AppBridgeTests::EveryQmlAnimationDurationIsAThemeToken` fails the build's tests otherwise). Easing: `OutCubic` by default, `OutQuint` for the two big panels, `OutBack` only for small pops.

**What animates:**

| Where | What |
|---|---|
| Pages | the new page fades in sliding 24 px from the right (forward) or left (back); `Router.direction` |
| Sidebar | width (compact ↔ full), label fade, "Playlists" heading collapse, playlists added by a sync fade in |
| Now Playing / queue drawer | slide (`panel`, OutQuint); Now Playing tabs: sliding underline, page fade; art settles back a little while paused |
| Lists | queue: add (fade + 0.96 → 1), remove (fade), displaced/move (slide), keyboard Ctrl+Up/Down |
| Queue drag | rows slide out of the way live, a translucent ghost follows the pointer, the row settles on drop (below) |
| Player bar | track change: the new art fades in over the old one and the title block eases in; seek fill glides to a new position |
| Buttons | press dip (IconButton 0.9, Button 0.97), hover fades, glyph cross-fade on icon change (play ↔ pause, thumb → filled thumb), one pop when a toggle turns on (like, shuffle, repeat) |
| Seek and volume | the handle grows in on hover (and a little more while dragged), the track thickens, the fill follows the value with a short glide |
| Menus, dialogs, suggestions | fade + scale from 96 % (menus), rise from 95 % (dialogs), suggestions drop 6 px in |
| Toasts | rise in (fade + scale), fade out, the others slide to close the gap |
| Skeleton, spinner, lyrics | shimmer/spinner/ambient tokens; the lyrics view's own animations read `fast`/`normal`/`slow` |

**Compact sidebar (ADR-0152).** Icon-only (72 px) is the default; the sidebar glyph at the top or **Ctrl+B** switches to the full 240 px and back, saved in `ui.sidebar.compact` (also a switch in Settings). The page is laid out once for the new width and slides under the sidebar while it animates (Main.qml: `anchors.leftMargin` = the sidebar's `targetWidth`, `Translate.x` = the animated width minus it), so a toggle costs one relayout, not one per frame. Icons keep a fixed 17 px inset so they don't move while the width animates; labels keep their full width and are clipped by the narrowing edge while they fade. In compact mode, hovering an entry shows its label as a tooltip to the right (300 ms; at once for keyboard focus), and playlists show their artwork or an initial tile. Accessible names are the labels in both modes; Tab, Up/Down and Enter behave the same.

**Queue drag (ADR-0153).**

```mermaid
sequenceDiagram
    participant U as Pointer
    participant D as DragReorder
    participant R as Rows (Translate y)
    participant G as Ghost
    participant M as QueueListModel
    U->>D: press on a handle: begin(index, y)
    U->>D: move > 4 px: update(y)
    D-->>G: visible, y = pointer − grab offset
    D-->>R: offsetFor(i) = ±pitch for rows between from and to (Behavior: motion.list)
    U->>D: release: finish()
    D->>M: move(from, to) (one engine queue move)
    M-->>R: rowsMoved (no reset); offsets back to 0 in the same frame, unanimated
    R-->>R: dropped row settles from the ghost's y into its slot
```

The model isn't touched while dragging, so a drag never floods the engine. Edge auto-scroll still works. `VariantListModel::ApplyRows` turns any queue change into removes, moves and inserts keyed by `itemId` (a reset only for a new queue or a shuffle of more than 32 steps), so keyboard moves, removals and "add to queue" animate too. Owned-playlist editing uses move-up/down buttons and its model resets through `CollectionStore`; it isn't animated yet.

**Surfaces (ADR-0151).** `Surface` = `acrylicRaised` + `hairline` edge + (when `elevated`) a MultiEffect shadow from `shadow` and `material.elevation`. Menus, dialogs and toasts are elevated; tooltips and the drag ghost aren't. **Solid surfaces (1.0.1, ADR-0232):** `solid: true` lays the `tint` over an opaque `base` (the theme background), so the result is opaque in every theme (light themes and user themes too; a contrast theme's tooltip token is the system button face, already opaque). Context menus and the Jam and Devices panels are solid: with no backdrop blur, the 8 % of the page that showed through them read as see-through. Tooltips and toasts stay translucent. Tests: `tst_polish.qml` `test_solidSurfaceIsOpaqueInDarkAndLightThemes`, `tst_menus.qml` `test_contextMenuIsSolid`, and a pixel check over a white page in `tst_jam.qml` `test_jamPanelIsSolid` and `tst_connect.qml` `test_devicesPanelIsSolid`. `acrylic` and `material.blur`/`saturation` are for the layer over moving backdrops (the visualizer work uses them); blur is drawn once for the backdrop, never per surface.

**Tests:** `tst_motion.qml` (speed scales every token, off zeroes them, loops stop, the Settings controls write the keys), `tst_sidebar.qml` (compact default, toggle button and Ctrl+B, animated width, persistence, animation-off jump, Tab/arrows/Enter and names in both modes, hover and keyboard tooltips), `tst_queue_drag.qml` (rows make room without touching the model, one move on drop, no move for a click or a drop in place, ghost lifetime, the queue's transitions read `motion.list` and are 0 when off), `tst_frames.qml` (frame-time scenarios, numbers in `docs/PERFORMANCE.md`), `AppBridgeTests` (`ThemeMotionScalesWithTheSpeedSettingAndTurnsOff`, `ThemeSurfaceTokensAreAllowlistedAndValidated`, `SettingsMotionAndSidebarKeysApplyLive`, `ApplyRowsProducesTheSmallestChange`, `QueueModelTrackChangesTouchOnlyTwoRows`, `EveryQmlAnimationDurationIsAThemeToken`).

## Tooltips, info buttons, slider labels and autoscroll (UI polish 2026-11-27)

```mermaid
stateDiagram-v2
    [*] --> Idle
    Idle --> Held: middle press over a vertical Flickable
    Idle --> Idle: middle press over nothing scrollable (passed on)
    Held --> Idle: release after a drag
    Held --> Sticky: release within 350 ms without dragging
    Sticky --> Idle: any click (consumed) or Esc
    Held --> Held: pointer offset from anchor sets speed
    Sticky --> Sticky: pointer offset from anchor sets speed
```

- **`ToolTip`** (design): a `T.ToolTip` sizes nothing by itself, so it now sets `implicitWidth`/`implicitHeight` (it was 0 x 0, which is why the text showed with no background). It lives on the overlay (above every element), sits above its parent, keeps `margins` from the window edge, wraps at `maxWidth` (320) and uses a dark acrylic `Surface` (`Theme.tooltip`, elevated). `delay` is `Theme.tooltipDelay`, the user's `ui.tooltip_delay_ms` (default 700, 0 to 3000; the Developer section of Settings offers 0 to 2000).
- **`InfoButton`** (design): a small "i" with an `explanation`. Hover shows it after the delay; a click shows it at once until the pointer leaves; opened from the keyboard it stays until focus moves. Its accessible name is "About <topic>" and the explanation is its description. Settings `Row2` has `info:`, and `Toggle` has `info:` too.
- **`Slider.liveValue`**: the snapped value under the handle while dragging (`live` stays off, so saving and seeking still happen on release). Labels beside sliders bind to it.
- **`AutoScroll`** (shell, in `Main.qml` at z 9, under toasts and popups): finds the innermost vertical `Flickable` under a middle press (skipping horizontal lists), scrolls it each frame by `min(90, (distance - 12)^1.35 * 0.045)` pixels, clamped to its bounds. While idle only the middle button is caught, so left and right clicks pass through; a separate full-window catcher exists only in sticky mode.

## Visualizer background (UI polish 2026-11-27, ADR-0160 to ADR-0162)

```mermaid
flowchart TB
    subgraph WIN["Main.qml (z order, bottom to top)"]
        direction TB
        VB["Loader: VisualizerBackground<br/>(skin component, z -1)"] --> AC["acrylic tint<br/>Theme.visualizerAcrylic"]
        AC --> UI["title bar + sidebar (transparent while shown),<br/>pages, player bar"]
    end
    subgraph VBI["VisualizerBackground.qml"]
        direction TB
        FA["FrameAnimation<br/>running: on screen, not minimised,<br/>motion on, not settled"] -->|"tick()"| AV["AudioVisualizer (C++)"]
        AV -->|"Engine::GetAudioSpectrum<br/>(shared, one FFT per frame)"| ENG["engine tap + analyzer"]
        AV -->|"band0..band7 (vec4), rms, beat,<br/>idle, time: one signal"| FX["ShaderEffect<br/>visualizer_{aurora,bars,radial,waves}.frag.qsb"]
        PAL["PaletteExtractor<br/>(album colours, eased)"] --> FX
        FX -->|"layer.textureSize = window × Theme.visualizer.resolution<br/>(¼ by default), bilinear upscale"| SOFT["soft, cheap 'blur'"]
    end
    NP["Now Playing / full-screen lyrics"] -->|"visualizer.fullscreen_background"| MODE{"visualizer · cover · palette"}
    MODE -->|visualizer| VB2["its own VisualizerBackground<br/>(main one paused while covered)"]
    MODE -->|cover| CB["CoverBackdrop: artwork,<br/>MultiEffect blur, acrylic"]
    MODE -->|"palette (visualizer off)"| PW["the palette wash, lyrics mesh"]
```

**What the user gets.** The music moves behind the whole app, under a dark translucent tint so text keeps its contrast. Settings > Visualizer: on/off (**on by default**, ADR-0161), style (Aurora, Mirrored bars, Radial, Waves), intensity 0–100 %, and the full-screen background (visualizer or cover art) for Now Playing and full-screen lyrics. Every style is tinted by the album palette (`PaletteExtractor`), with colours easing on a track change.

**Pieces.**

| Piece | File | Notes |
|---|---|---|
| `AudioVisualizer` | `app/Public/Visualizer/AudioVisualizer.h` | One `tick()` per frame: one `Engine::GetAudioSpectrum` read (through `VisualizerBackend`, faked in tests), eight `vec4` band properties plus `rms`, `peak`, `beat`, `idle` and `time`, one `levelsChanged`. `active` turns the engine tap on (reference-counted across visualizers); reads less than 4 ms apart share one FFT. `idle` eases to 1 without fresh audio and the shaders blend in a synthetic motion; `time` runs at a speed that follows the loudness and eases to 0 when not playing; `settled` stops the FrameAnimation once at rest |
| `VisualizerBackground.qml` | `app/qml/visualizer/` | The skin component. `running` (the host's "not covered"), `style`, `intensity`, `playing`, `paletteSource`, `acrylic`. Draws only while `running`, the window is shown and not minimised, and motion is on |
| Shaders | `app/shaders/visualizer_*.frag` | Four styles, one uniform block (`time, aspect, intensity, rms, beat, idle, shade, band0..7, color0..3`), compiled by `qsb` at build time (Qt ShaderTools, as for the lyrics mesh). ALU only, no textures, no loops over pixels |
| `CoverBackdrop.qml` | `app/qml/visualizer/` | The "cover art" full-screen background: a 120 px decode of the artwork, `MultiEffect` blur (`Theme.material.blur`, `saturation`), the `visualizerAcrylic` tint. Static: no per-frame work |

**Acrylic, cheaply.** A real blur of a layer that changes every frame needs a multi-pass filter every frame. Instead the shader renders into a `layer` at a quarter of the window size (`Theme.visualizer.resolution`) and the scene graph upscales it with bilinear filtering: a sixteenth of the pixels, and the upscale is the softness. The shaders already use soft edges, so nothing aliases. A dark translucent fill (`Theme.visualizerAcrylic`, 70 % near-black by default) sits on top; the title bar and sidebar turn transparent while the visualizer is shown (`Binding`s in Main.qml, restored when it is off), the player bar keeps its surface.

**When it runs.** Minimised or hidden: no frames and the tap is off (the window also releases its graphics resources, 9.7.3). Covered by Now Playing: the window's instance pauses while Now Playing's own one runs. Paused or stopped: the levels ease to rest over about a second, then the animation stops. The WebView2 fallback has no PCM: the idle motion plays while music plays and Settings says why. Windows "Animation effects" off (or the app's own motion setting, through `Theme.motion`): a still palette gradient, tap off. High contrast: no visualizer at all.

**Switching from the player (ADR-0189).** Now Playing (top corner over the artwork side) and full-screen lyrics (the compact player, next to exit full screen) carry a `BackgroundToggle`: two icon buttons, Visualizer (our new `visualizer` bars icon) and Cover art (`image`), with tooltips that are also their accessible names and `Accessible.checked` on the active one. They write `visualizer.fullscreen_background` through `AppSettings.setValue`, the same key as Settings, so all three stay in sync through `AppSettings.revision`. With the visualizer off in Settings or in high contrast, the first button becomes the album colours (`palette` icon) and its tooltip says why; with the fallback player it still offers the visualizer and explains that it shows its idle motion. It never sits dead.

![Animated: the cover fades in over a fully drawn visualizer, then the visualizer starts under the opaque cover and the cover fades out, under one constant tint](../diagrams/background-crossfade.svg)

```mermaid
stateDiagram-v2
    [*] --> showing: first appearance (instant)
    showing --> loading: mode changes
    loading --> fadingUp: incoming layer ready and above the shown one
    loading --> underneath: incoming layer ready and below a shown one
    underneath --> fadingDown: set to 1 under the opaque upper layer
    fadingUp --> showing: upper layer opaque → lower layers unloaded
    fadingDown --> showing: upper layer at 0 → unloaded
    fadingUp --> fadingDown: toggled back mid-fade (reverses from its opacity)
    fadingDown --> fadingUp: toggled back mid-fade
```

`FullScreenBackground` (`app/qml/visualizer/`) holds the three layers bottom to top: the host's palette layer (`paletteComponent`: Now Playing's wash, the lyrics mesh), the visualizer and the blurred cover, under one `Theme.visualizerAcrylic` tint (the visualizer's own `acrylic` and the cover's `tinted` are off), whose opacity is the larger of the two tinted layers so it holds still while they trade places. A switch waits until the incoming layer is ready: the cover decoded (`CoverBackdrop.ready`; its first artwork then appears without its own fade, later artwork changes still fade), the visualizer created and running for a frame. Then only the upper of the two layers moves, over twice `Theme.motion.slow` with `InOutCubic` (no front-loaded first frame); the duration scales with the distance left, so a second toggle reverses from wherever the fade is. Layers load only while wanted or visible. Animation off: instant. `FullScreenLyrics` uses it with `active: visible`, so its first appearance is instant too.

Measured with frame captures across a switch (`ytm_lyrics_tests BackgroundToggleScreenshotsAndFrames`, debug build, 1280x720, 41 to 46 frames per switch): the largest frame-to-frame change is 8 % of the whole change in all four cases (Now Playing and full screen, each direction), and no frame is darker than both ends (no blank or black frame).

**Skins** override `VisualizerBackground` like any component (`docs/ui/THEMING_AND_SKINS.md`); themes set `visualizerAcrylic` and the `visualizer` group (`opacity`, `resolution`). Skins can't bring shaders: the four `.qsb` files are compiled into the app.

Tests: `ytm_visualizer_tests` (the model with a fake backend: tap on only while active, one signal per frame, bands in order, idle and time follow playback, settles after stop; every style compiles and draws in a real window; an unknown style falls back; not running hides it and turns the tap off; motion off is a still gradient with the tap never enabled). With `YTM_SCREENSHOT_DIR` set it also writes `visualizer-<style>.png` and measures frame times (`docs/PERFORMANCE.md`). `tst_visualizer.qml`: the settings allowlist (styles, intensity range, full-screen choice) and which background Now Playing picks for each combination. `tst_background_toggle.qml`: the toggle writes the setting both ways and follows Settings, accessible names, the visualizer-off variant, both layers present and drawn mid-fade in Now Playing and full screen with a constant tint, reversal mid-fade, palette to cover, animation off is instant. With `YTM_SCREENSHOT_DIR`, `ytm_lyrics_tests BackgroundToggleScreenshotsAndFrames` writes the toggle screenshots at 1280x720 and 1920x1080 and checks the frame captures.

## Migrate & sync page (ADR-0191 to ADR-0195)

```mermaid
flowchart TD
    S["Settings > General<br/>Library header"] --> P[MigratePage]
    P -->|"service (default: Migration singleton)"| B[MigrationBridge]
    B -->|commands| E["Engine::Migration()"]
    E -->|Events::MigrationChanged| B -->|state, reviewItems| P
```

- Route `migrate`. `MigratePage` reads everything through `service` (the `Migration` singleton; `tst_migrate.qml` passes a stand-in with the same shape), so every state can be tested and screenshotted without an engine.
- Sections: 1. source (Connect Spotify with the numbered `GuideStep` guide while no client id is saved, then "Connect Spotify"; or the export with its four steps and a FolderDialog), 2. what to bring over (toggles per part and per playlist, the time estimate), progress (bar, counts, current song, Pause/Resume/Cancel), the review list (candidates with "Use this", own search, skip, "Add the chosen songs"), and Two-way sync (source of truth, pairs, preview with "I understand N songs will be removed", running pairs with guard prompts, Undo, the off switch).
- `MigrationBridge` holds no token: `state` is `SnapshotToVariant(MigrationSnapshot)`; titles are untrusted and rendered by `Label`/`Toggle` (plain text). `copyRedirectUri()` puts the redirect URI on the clipboard; the client id and port are settings (`migration.spotify_client_id`, validated as 32 hex characters by SettingsBridge; `migration.spotify_port`).
- Screenshots: run `ytm_qml_tests -input tests/qml/tst_migrate.qml` with `YTM_SHOTS_DIR` set (QuickTestMain exposes it as `ytmShotsDir`).

## Phone shell (14.5, ADR-0280 to ADR-0285)

The phone UI lives in `app/qml/mobile/` (prefix `M`) in the same `YtmDesktop` module; `docs/ui/MOBILE_UX.md` "As built (14.5)" lists the components. It reuses the desktop's singletons (Theme, ThemeManager, Actions, ItemMenus, PlayerUi, the Router API) and adds `MTokens` and `MOverlays` (QML) and `MobilePlatform` (C++). Desktop QML is unchanged except `MenuItem.shown`/`destructive` (ADR-0283). `ytm-mobile-preview` (debug builds only, ADR-0285) shows it at phone size:

```
ytm-mobile-preview [--width 412 --height 915] [--theme default|amoled|nord|catppuccin_mocha|system] [--light --seed #3b6ea5] [--font-scale 2] [--insets 24,24,0,0]
                   [--api 34] [--screen-reader] [--scenario search|library|detail|playlist|settings|account|themes|context|nowplaying|snackbar|scrolled]
                   [--shot file.png]
```
