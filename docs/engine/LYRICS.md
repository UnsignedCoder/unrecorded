# Lyrics and share cards

> **When to read this:** touching lyrics providers, the LRC parser, lyrics sync, the lyrics view, or share cards.

**Status:** Planned (Phase 8)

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
- [ ] 8.4 Lyrics view (QML)
- [ ] 8.5 Share mode: selection, templates, aspect ratios, auto-fit, footer
- [ ] 8.6 ShareCardRenderer: 3× grab, Save/Copy/Share, golden-image tests

**Exit M8:** on a 30-track set, highlighting stays within ±100ms (by ear and drift-meter); a multi-verse selection saves a PNG and opens the share sheet.

## Open questions / to fill in during implementation

- Spike result: which client and params return `timedLyricsData`.
- LRCLIB match tolerance on duration.
- Confidence score scale and the cut-off between providers.
- Where the per-track offset is stored (LyricsCache entry vs. settings).
- Split threshold between "tall layout" and "multiple pages" for long selections.
