# Lyrics and share cards

> **When to read this:** touching lyrics providers, the LRC parser, lyrics sync, the lyrics view, or share cards.

**Status:** Phase 8 in progress. App side (view, share mode, share cards: 8.4 to 8.6) built 2026-11-26 against the `Lyrics.h` contract; providers, parser and LyricsSync (8.1 to 8.3) are the engine half.

![Animated lyrics sync: the active lyric line fills left to right as the playhead moves, then dims when the next line takes over](../diagrams/lyrics-sync.svg)

The playhead is the audio engine's sample clock, not a UI timer. `LyricsSync` binary-searches the active line and the view interpolates progress at the display refresh rate. The active line fills (word by word when timing exists, otherwise a smooth per-line fill) and past lines dim.

## Provider chain

```mermaid
flowchart TD
    T["track changed"] --> LC{"LyricsCache hit?"}
    LC -- yes --> S["LyricsSync"]
    LC -- no --> A["a. YTM timed lyrics<br/>timedLyricsData"]
    A -- miss --> B["b. LRCLIB<br/>/api/get title, artist, album, duration"]
    B -- miss --> B2["LRCLIB /api/search"]
    B2 -- miss --> C["c. YTM plain lyrics<br/>unsynced, still shareable"]
    A -- hit --> P["LrcParser"]
    B -- hit --> P
    B2 -- hit --> P
    C --> V["unsynced view"]
    P --> CACHE["LyricsCache<br/>with source attribution"]
    CACHE --> S
```

Each provider implements `ILyricsProvider` and returns a confidence score.

## Share mode

```mermaid
flowchart LR
    SEL["select lines<br/>click, shift-click, drag,<br/>select verse, no limit"] --> TPL["template<br/>blurred art, palette,<br/>solid, minimal, mesh still"]
    TPL --> AR["aspect<br/>1:1, 4:5, 9:16"]
    AR --> FIT["auto-fit type<br/>tall layout or pages"]
    FIT --> R["ShareCardRenderer<br/>grabToImage at 3x"]
    R --> SAVE["Save PNG"]
    R --> COPY["Copy image"]
    R --> SHARE["Windows share sheet"]
```

## Lyrics view as built (8.4, ADR-0042)

```mermaid
sequenceDiagram
    participant FA as FrameAnimation (QML)
    participant M as LyricsModel (C++)
    participant B as LyricsBackend
    participant D as LyricsLine delegates
    Note over M,B: track change → Fetch once (only while lyrics are on screen)
    B-->>M: Document (OffsetMs kept by the model)
    loop every display frame while playing
        FA->>M: tick()
        M->>B: Clock() (at most every 100 ms)
        M->>M: anchor + elapsed (ignore jitter < 30 ms, repeats)
        M->>B: Locate(doc, position − offset)
        M-->>D: cursorChanged / fillWordChanged / progressChanged (only what changed)
    end
    D->>M: click a line → seekTarget = StartMs + offset → PlayerBridge.seek
```

```mermaid
stateDiagram-v2
    [*] --> idle: no track
    idle --> loading: track + view shown
    loading --> ready: document
    loading --> none: no lyrics
    loading --> error: failure
    error --> loading: Retry
    ready --> loading: next track
    state ready {
        [*] --> following
        following --> manual: wheel / drag
        manual --> following: Back to now
        following --> selecting: Share lyrics
        manual --> selecting: Share lyrics
        selecting --> following: Cancel
    }
```

| Piece | What it does |
|---|---|
| `LyricsBackend` (`app/Public/Lyrics`) | The seam: Fetch, SetOffset, Clock, Locate. `MakeEngineLyricsBackend` is the only place that touches the Engine; until the engine half lands it adapts plain lyrics (`TODO(phase8-merge)`) |
| `LyricsModel` | Rows (text, times, verse, words, selected), status (idle/loading/ready/none/error), cursor, fill, gap, offset nudge (±50 ms, clamped ±10 s), share selection |
| `LyricsView.qml` | Side panel (Now Playing's Lyrics tab) and full screen (overlay on Now Playing; Esc leaves). Mesh-gradient palette background, toolbar (Share lyrics, nudge with "In sync"/"+150 ms", text size small/medium/large = `lyrics.font_size`, full screen), eased auto-scroll keeping the active line a third from the top, "Back to now" pill, attribution footer, skeleton / empty / ErrorState with Retry |
| `LyricsLine.qml` | Active line bright and scaled 1.05 (laid out at the scaled width, so no reflow), past dimmed, upcoming muted; karaoke wipe per word; gap dots above the next line; click to seek |
| Unsynced lyrics | A plain list, no highlight, no seeking, still shareable |

## Share cards as built (8.5, 8.6, ADR-0043, ADR-0044)

```mermaid
flowchart LR
    V["LyricsView selection<br/>click · Shift+click · drag ·<br/>double-click / Select verse · Select all"] -->|"selectedLines ('' = verse break)"| P["SharePanel"]
    P -->|"fitLyrics(lines, box, 32 → 16)"| R["ShareCardRenderer"]
    R -->|"fits"| C["ShareCard at that size"]
    R -->|"too long"| CH{"user picks"}
    CH -->|"Tall card"| C
    CH -->|"Split into pages"| C
    C -->|"grabToImage 3×"| OUT["Save PNG (all pages) ·<br/>Copy image · Share (current page)"]
```

- **Templates:** blurred art + dark gradient, palette gradient, solid colour (8 swatches incl. two from the album, plus a hue slider), minimal dark, minimal light, mesh still. **Aspects:** 1:1 (1080²), 4:5 (1080 × 1350), 9:16 (1080 × 1920).
- **Auto-fit threshold:** 32 down to 16 units on the 360-unit card (96 → 48 px exported). Below 16 the user picks a tall card or pages; pages keep verses together when they fit.
- **Footer:** artwork thumbnail, title, artist, and the optional "Unrecorded" text mark (toggle); a page counter on multi-page cards.
- **Save** opens the system file dialog (Pictures, "Title lyrics.png"); multi-page saves write `name-page-1.png` … beside it. **Copy** puts the image and "Title · Artist" on the clipboard. **Share** opens the Windows share sheet with the image (in memory). Results are toasts.
- **Skins:** `LyricsView` and `ShareCard` are SkinManager components.
- **Tests:** `ytm_lyrics_tests` (model, clock, fill, offset, selection, caps, fit and pages, save paths, golden card, tick cost), `tst_lyrics.qml` (highlight and auto-scroll, manual scroll, unsynced, selection gestures, share panel fit/pages/tall, Now Playing hosting).

## Design decisions

- **The YTM lyrics viewer is not used.** Custom Spotify-style time-synced highlighting.
- **LrcParser:** standard LRC, enhanced word-level `<mm:ss.xx>` tags, offset tags. Verse grouping by blank lines or gaps over 4s. Per-track user offset nudge in ±50ms steps, persisted.
- **LyricsSync:** driven by the audio sample clock, binary search for the active line, word-level fill when available, instrumental-gap indicator.
- **View:** full-screen and side-panel modes with an animated album-palette gradient. Active line bright and scaled, past lines dimmed, upcoming muted. Eased auto-scroll; click a line to seek. Manual scroll pauses auto-scroll and shows a "Back to now" pill. Font-size setting; karaoke word wipe when word timing exists.
- **Share cards:** footer with artwork thumbnail, title, artist and an optional small app mark. Share goes through `IDataTransferManagerInterop`.

## Tasks (from the plan)

- [ ] 8.1 Providers chain: YTM timed spike (mobile music client context), LRCLIB, YTM plain, LyricsCache with attribution
- [ ] 8.2 LrcParser: LRC + word tags + offset, verse grouping, ±50ms nudge
- [ ] 8.3 LyricsSync: sample clock, binary search, word/line fill, gap indicator
- [x] 8.4 Lyrics view (QML)
- [x] 8.5 Share mode: selection, templates, aspect ratios, auto-fit, footer
- [x] 8.6 ShareCardRenderer: 3× grab, Save/Copy/Share, golden-image tests

**Exit M8:** on a 30-track set, highlighting stays within ±100ms (by ear and drift-meter); a multi-verse selection saves a PNG and opens the share sheet.

## Open questions / to fill in during implementation

- Spike result: which client and params return `timedLyricsData`.
- LRCLIB match tolerance on duration.
- Confidence score scale and the cut-off between providers.
- Where the per-track offset is stored (LyricsCache entry vs. settings).
- ~~Split threshold between "tall layout" and "multiple pages" for long selections.~~ 16 units on a 360-unit card (48 px exported); past it the user picks (ADR-0044).
