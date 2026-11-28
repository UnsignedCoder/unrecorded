# Lyrics and share cards

> **When to read this:** touching lyrics providers, the LRC parser, lyrics sync, the lyrics view, or share cards.

**Status:** Phase 8 built 2026-11-26: providers, parser, cursor, cache, nudge, live position (Engine API v4), plus the lyrics view, share mode and share cards.

![Animated lyrics sync: the active lyric line fills left to right as the playhead moves, then dims when the next line takes over](../diagrams/lyrics-sync.svg)

The playhead is the audio engine's sample clock, not a UI timer. The view calls `Engine::GetPlaybackPosition()` every display frame (lock-free: it reads the native Player's atomics) and passes it to `Lyrics::Locate`, which binary-searches the active line and word and reports gaps. The active line fills (word by word when timing exists, otherwise a smooth per-line fill) and past lines dim.

## Provider chain

```mermaid
flowchart TD
    T["Engine::GetSyncedLyrics(videoId)"] --> LC{"LyricsCache hit?<br/>(hashed file, TTL)"}
    LC -- "yes (or a remembered 'none')" --> N["apply stored nudge"] --> S["UI: Locate per frame"]
    LC -- no --> D["describe: one next call<br/>lyrics browse id, title, artist, album, duration"]
    D --> A["a. YTM timed lyrics<br/>browse MPLYt as ANDROID_MUSIC, no cookies<br/>confidence 100"]
    A -- "nothing / error" --> B["b. LRCLIB /api/get<br/>title, artist, album, duration (±2 s)<br/>synced 90, plain 45"]
    B -- "404" --> B2["LRCLIB /api/search<br/>scored here: synced 80 / 60, plain 40"]
    B -- "< 70" --> C
    B2 -- "< 70" --> C["c. YTM plain lyrics<br/>unsynced, still shareable<br/>confidence 50"]
    A -- "≥ 70" --> P["Document"]
    B -- "≥ 70" --> P
    B2 -- "≥ 70" --> P
    C --> BEST["best answer ≥ 40, else none"] --> P
    P --> CACHE["LyricsCache<br/>with source attribution"] --> N
```

Each provider implements `ILyricsProvider` (`engine/Public/Lyrics/LyricsProvider.h`) and returns a `ProviderAnswer` with a confidence score, `nullopt` for a clean miss, or an error for a failure worth retrying. `LyricsService` runs the chain (`engine/Public/Lyrics/LyricsService.h`).

| Provider | File | Request | Notes |
|---|---|---|---|
| YTM timed | `YtmTimedProvider.h` | `MusicApi::GetTimedLyrics`: `browse {browseId: MPLYt…}` as `ANDROID_MUSIC` 7.21.50, no cookies, InnerTube RateLimiter | `timedLyricsData[]` cue ranges; `♪` cues are instrumental markers; attribution from `sourceMessage` ("Source: Musixmatch"). ADR-0041 |
| LRCLIB | `LrclibProvider.h` | `GET https://lrclib.net/api/get?…`, then `/api/search?…` | Host pinned, redirects off, 512 KB / 2 MB caps, JSON depth 16, own limiter (2 burst, 1/s), `Unrecorded/<version>` UA, opt-out `lyrics.lrclib`. ADR-0042 |
| YTM plain | `YtmPlainProvider.h` | `MusicApi::GetLyrics` (WEB_REMIX browse) | `FromPlainLyrics`: one unsynced line per text line, blank lines start verses |

### Confidence scale

0..100, constants in `Lyrics::Confidence`:

| Score | Answer |
|---|---|
| 100 | YTM timed lyrics (the exact video) |
| 90 | LRCLIB `/api/get` synced (server matched title, artist, album, duration ±2 s) |
| 80 | LRCLIB search synced: same normalised title and artist, duration within ±2 s |
| 60 | LRCLIB search synced, title only contains (or is contained in) ours |
| 50 | YTM plain lyrics |
| 45 / 40 | LRCLIB plain lyrics (get / search) |

**Cut-offs:** the chain stops at the first answer **≥ 70** (`AcceptAtOnce`). Otherwise it keeps the best answer **≥ 40** (`Minimum`) and tries the next provider; below 40 is discarded (a wrong song's lyrics are worse than none). Without a known duration, LRCLIB search scores 10 lower and `/api/get` is skipped.

**Matching (LRCLIB search):** titles and artists are folded (ASCII lower case, `(…)` and `[…]` removed, punctuation collapsed). The title must be equal or one must contain the other (3+ characters); our artist must appear in theirs (`"A, B"` and `"A feat. B"` still match `A`); the duration must be within **±2 s** (`DurationToleranceMs`, the same tolerance as LRCLIB's own get). Instrumental records are skipped.

## LrcParser and the timing model

`Lyrics::ParseLrc(text, trackDurationMs)` and `Lyrics::ParsePlain(text)` (`engine/Public/Lyrics/LrcParser.h`), ADR-0040.

```mermaid
flowchart LR
    IN["LRC text (untrusted)"] --> SAN["per line: SanitizeText<br/>UTF-8, controls, 2 KB"]
    SAN --> ST["leading stamps<br/>[mm:ss(.xx)] ×64, [offset:], tags ignored"]
    ST --> W["word stamps <mm:ss.xx>"]
    W --> FOLD["fold [offset:], clamp 0..24 h"]
    FOLD --> AS["AssembleTimed (shared with YTM timed)<br/>stable sort · markers → line ends + verse breaks<br/>EndMs · words clamped · verses"]
    AS --> DOC["Document"]
```

- Stamps: `[mm:ss]`, `[mm:ss.x]`, `[mm:ss.xx]`, `[mm:ss.xxx]`, `[mm:ss:xx]`; several on one line repeat it (word timing shifted along). Minutes have at most 5 digits, so `[99999999:99]` is not a time and nothing overflows.
- `[offset:±ms]` is folded in at parse time (LRC sign: positive = earlier). Metadata tags are ignored. Untimed text in a timed file is dropped; a file with no stamp at all is plain lyrics.
- Empty or `♪`-only timed lines are **instrumental markers**: not displayed, they end the line before them and start a new verse.
- `EndMs`: the next line's start, an explicit end (marker, trailing word stamp, YouTube cue end) or the track's end.
- **Verse grouping:** a blank source line, a marker, or a gap over 4 s starts a new verse.
- **Caps:** 1 MiB input, 20,000 source lines, 5,000 lines, 64 stamps per line, 256 words per line (beyond: text kept, word timing dropped), 2 KB per line. Never throws.

## LyricsSync: `Lyrics::Locate`

Pure, allocation-free, safe on any document (every time it reads is bounded).

```mermaid
stateDiagram-v2
    [*] --> Intro: before the first line
    Intro --> Line: playhead reaches a line
    Line --> Line: next line starts
    Line --> Gap: sung end passed and the next line is over 4 s away
    Gap --> Line: next line starts
    Line --> Outro: after the last line (no gap dots)
    note right of Intro: bInGap if the first line is over 4 s in
```

- `Position = PositionMs − Doc.OffsetMs` (the user nudge, positive = lyrics later).
- `LineIndex` by binary search; `LineProgress` from the line start to its **sung end**: an explicit end, or at most 8 s after the start when the line simply runs into the next one (`LineHoldMs`), so a long silence reads as a gap.
- `WordIndex` / `WordProgress` by a second binary search inside the line (`WordIndex` 0 with progress 0 before the first word; −1 without word timing).
- `bInGap` / `GapProgress`: in the intro when the first line is over 4 s in, and between a line's sung end and the next line when that stretch is over 4 s. During a gap `LineIndex` stays on the last sung line. No gap after the last line.
- Unsynced documents: `LineIndex` −1 always.

## Cache and nudge

- **LyricsCache** (`cache/lyrics`, ADR-0043): one JSON file per track named `sha256("unrecorded.lyrics.v1:" + videoId).json`; ids are validated (11 of `[A-Za-z0-9_-]`) before any disk access. Keeps `Origin` and `Attribution`. **TTL:** synced 30 days, unsynced 7 days (a synced version may appear later), "no provider has lyrics" 1 day. A failure of every provider is not cached. Entries are re-validated on load and deleted when bad; the folder is pruned once per run (temp files, older than 30 days, more than 5,000 entries).
- **Nudge** (8.2.3): `Engine::SetLyricsOffset(videoId, ms)` stores it in `lyrics_offsets.json` in the **roaming data folder** (hashed keys), not in the cache entry, so clearing the cache never loses it. 50 ms steps, ±10 s, 0 removes it. `GetSyncedLyrics` returns it in `Document::OffsetMs`; the view applies changes to the copy it holds.
- **Setting `lyrics.lrclib`** (default on): `EngineOptions::bLyricsLrclib` at startup, `Engine::SetLrclibEnabled` live. Off means no request is sent to lrclib.net. See `docs/SECURITY.md` (M8).

## Engine API (v4)

```cpp
void GetSyncedLyrics(const std::string& VideoId, Completion<std::optional<Lyrics::Document>> Done);
void SetLyricsOffset(const std::string& VideoId, std::int64_t OffsetMs);
void SetLrclibEnabled(bool bEnabled);
std::chrono::milliseconds GetPlaybackPosition() const;   // lock-free, per frame
Lyrics::Cursor Lyrics::Locate(const Lyrics::Document& Doc, std::int64_t PositionMs);
```

`ytm-cli lyrics [--no-lrclib] [--refresh] <videoId>` prints the chosen source, whether it is synced, and every line with its times (same cache files as the app).

## Share mode

```mermaid
flowchart LR
    SEL["select one block of lines<br/>click next to it, Shift+click,<br/>drag, select verse, no limit"] --> TPL["template<br/>blurred art, palette,<br/>solid, minimal, mesh still"]
    TPL --> AR["aspect<br/>1:1, 4:5, 9:16"]
    AR --> FIT["auto-fit type<br/>tall layout or pages"]
    FIT --> R["ShareCardRenderer<br/>grabToImage at 3x"]
    R --> SAVE["Save PNG"]
    R --> COPY["Copy image"]
    R --> SHARE["Windows share sheet"]
```

## Lyrics view as built (8.4, ADR-0044)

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
        selecting --> following: Cancel, or closing the card editor
    }
```

| Piece | What it does |
|---|---|
| `LyricsBackend` (`app/Public/Lyrics`) | The seam: Fetch, SetOffset, Clock, Locate. `MakeEngineLyricsBackend` is the only place that touches the Engine: `GetSyncedLyrics`, `SetLyricsOffset`, `GetPlaybackPosition` and `Lyrics::Locate`. |
| `LyricsModel` | Rows (text, times, verse, words, selected), status (idle/loading/ready/none/error), cursor, fill, gap, offset nudge (±50 ms, clamped ±10 s), share selection |
| `LyricsView.qml` | Side panel (Now Playing's Lyrics tab) and the full-screen card (below). Mesh-gradient palette background in the side panel, toolbar (Share lyrics, nudge with "In sync"/"+150 ms", text size small/medium/large = `lyrics.font_size`, full screen), eased auto-scroll keeping the active line a third from the top, "Back to now" pill, attribution footer, skeleton / empty / ErrorState with Retry |
| `LyricsLine.qml` | Active line bright and scaled 1.05 (laid out at the scaled width, so no reflow), past dimmed, upcoming muted; karaoke wipe per word; gap dots above the next line; click (or Enter) to seek. In share mode Enter picks the focused line like a click, and lines that can't join the selection are dimmed further |
| `FullScreenLyrics.qml` | The full-screen layer: background, the morphing card with a LyricsView in it, the compact player (`FullScreenPlayer.qml`) |
| Unsynced lyrics | A plain list, no highlight, no seeking, still shareable |

## Full-screen lyrics card (UI polish, ADR-0177)

```mermaid
stateDiagram-v2
    [*] --> panel
    panel --> morphingIn: full-screen button / F11
    morphingIn --> card: progress reaches 1 (Theme.motion.slow, OutCubic)
    morphingIn --> morphingOut: toggled back mid-way (retargets from where it is)
    card --> morphingOut: Esc / F11 / exit button / Now Playing closes / Windows leaves full screen
    morphingOut --> panel: progress reaches 0
    morphingOut --> morphingIn: toggled again
    state card {
        [*] --> controls
        controls --> idle: 3 s without pointer movement, focus not in the player
        idle --> controls: pointer moves, a key, or Tab into the player
    }
    note right of panel
        animation off: panel and card swap at once
    end note
```

Full screen hides everything that isn't the lyrics: the window goes really full screen (`showFullScreen`, restored to maximised or normal on exit), the cover art is gone, and the side panel morphs into a centred card floating over the full-screen background.

- **Layer:** `FullScreenLyrics` is built by Now Playing on first use and parented to the window's content item (z 9: above the title bar and player bar, under toasts and menus). It draws the background chosen in Settings (`visualizer.fullscreen_background`, ADR-0162: the visualizer, the blurred cover, or the palette mesh when the visualizer is off), fading in with the morph. It is a `FullScreenBackground`, so a switch cross-fades (ADR-0189, `docs/ui/QT_UI.md` "Visualizer background").
- **Morph:** one `progress` value from 0 (the side panel's rectangle, re-mapped from the Lyrics tab's slot whenever the window changes size) to 1 (the centred card: 62 % of the width, 640 to 1100 px, full height less the player). x, y, width, height and the corner radius interpolate; the card is a dark acrylic `Surface` (`Theme.acrylic`, elevated). The LyricsView inside is laid out once at the card's final size, left-aligned, and fades in from 35 % of the morph, so no line re-wraps per frame.
- **Bars:** `PlayerUi.lyricsImmersive` is true once the card covers the window. The title bar and player bar hide (TitleBar.qml, PlayerBar.qml), Now Playing is disabled (out of the Tab order), and its own background and side-panel lyrics pause. `WindowChrome` answers HTCLIENT everywhere in full screen (no resize borders, no caption).
- **Header:** the LyricsView toolbar is the card's header (share, sync nudge with "In sync", text size, exit), set off by a hairline. Nothing else is under it any more, so nothing overlaps the tab labels as before.
- **Compact player:** a slim acrylic bar under the card: art, title and artist, previous / play / next, a thin seek bar on its top edge, the times, mute and volume, the background switch (visualizer or cover art, ADR-0189) and exit full screen. It fades out after 3 s without pointer movement (the cursor hides too) and comes back on movement or a key. It never hides while keyboard focus is in it, while hovered, or while a slider is dragged.
- **Keys:** Esc leaves (Main.qml's innermost-first Esc), F11 toggles while Now Playing is open, Space still plays and pauses, Tab stays inside the layer.
- **Kept:** active-line highlight and karaoke wipe, click to seek, manual scroll with "Back to now", share mode, accessible names ("Full-screen lyrics", "Player").

## Share cards as built (8.5, 8.6, ADR-0045, ADR-0046)

```mermaid
flowchart LR
    V["LyricsView selection (one block)<br/>click next to it · Shift+click · drag ·<br/>double-click / Select verse · Select all"] -->|"snapshot: lines, title, artist,<br/>art, palette (copied once)"| P["SharePanel"]
    P -->|"fitLyrics(lines, box, 32 → 16)"| R["ShareCardRenderer"]
    R -->|"fits"| C["ShareCard at that size"]
    R -->|"too long"| CH{"user picks"}
    CH -->|"Tall card"| C
    CH -->|"Split into pages"| C
    C -->|"grabToImage 3×"| OUT["Save PNG (all pages) ·<br/>Copy image · Share (current page)"]
```

- **Templates:** blurred art + dark gradient, palette gradient, solid colour (8 swatches incl. two from the album, plus a hue slider), minimal dark, minimal light, mesh still. **Aspects:** 1:1 (1080²), 4:5 (1080 × 1350), 9:16 (1080 × 1920).
- **Story background (ADR-0189):** for 1:1 and 4:5, "Story background" (on by default, a switch under Size) exports a 9:16 image (1080 × 1920): the card itself, scaled to 84 %, centred with 20-unit rounded corners and a soft drop shadow, over a full-bleed backdrop in the card's style, so a story post fills the phone screen with no black around the card. Off, the card exports at its own size as before. 9:16 cards and the tall layout stay one layer (the switch is hidden for 9:16; for a tall card it is disabled and says why).

```mermaid
flowchart TB
    subgraph FRAME["ShareCard, story frame: 360 × 640 units → 1080 × 1920 PNG"]
        direction TB
        BD["backdrop (full bleed, the card's style)<br/>blurred art: larger, more blurred, darker copy ·<br/>palette: the gradient extended ·<br/>solid: the same colour a shade darker ·<br/>minimal: a subtle tone · mesh: the mesh extended"]
        SH["shadow: rounded shape the size of the scaled card<br/>(MultiEffect drop shadow)"]
        FACE["face: the 1:1 or 4:5 card exactly as without the story<br/>(same fit and wrap), scale 0.84, centred,<br/>backgrounds masked to rounded corners (3× mask)"]
        BD --> SH --> FACE
    end
    P["SharePanel: story (default on) → ShareCard.story"] --> FRAME
    FRAME -->|"grabToImage 3× of the whole frame"| OUT["Save PNG · Copy image · Share"]
```

  The preview is the same item scaled into the panel, so it is the export. Implementation: `ShareCard.story` and `storyFrame` (story on, 1:1 or 4:5, not tall); the card's content is the `face` item (360 wide, its own aspect height), scaled into the frame, its backgrounds one layer with a rounded mask drawn at 3× (so the export edge stays crisp) and the text and footer outside that layer, sharp. A skin's card without `story` simply never gets it.
- **Auto-fit threshold:** 32 down to 16 units on the 360-unit card (96 → 48 px exported). Below 16 the user picks a tall card or pages; pages keep verses together when they fit.
- **Footer:** artwork thumbnail, title, artist, and the Unrecorded mark: Off, Text (the wordmark), Icon (our logo mark, `resources/brand/unrecorded-mono*.svg` from `tools/brand/make_brand.py`) or Both (icon and wordmark side by side), a segmented control like Size (ADR-0178). The icon is drawn in the card's ink (white, or near-black on light cards) from the SVG at 4x its card size, 18 units alone and 13 beside the wordmark, at the footer's bottom right in every aspect (the footer is the same 360-unit strip on 1:1, 4:5 and 9:16). Not persisted, like the other card options. A page counter on multi-page cards.
- **Selection is one block (ADR-0183):** with nothing selected any line or verse starts it. Then the line just above or below extends it, Shift+click (or Shift+Enter) fills up to any line, the block's first or last line deselects, and a click anywhere else (inside the block, or away from it) changes nothing; lines that can't join are dimmed. A verse joins only if it touches the block; a drag starts only on a line that could be picked. Emptying the block frees the next pick. Enter on a focused line follows the same rules.
- **Snapshot (ADR-0179):** "Create card" copies the selected lines, title, artist, artwork URL and palette into the editor. The preview and every export read only that copy, so a track change, a lyrics reload or any player event leaves the card as it was. During line selection, a new song (or a reload) ends the selection with a toast ("The song changed, so the lyrics selection was cleared.").
- **Closing the editor ends the share flow:** X or Esc clears the selection and returns the lyrics to normal (auto-scroll following the song), like Cancel.
- **Save** opens the system file dialog (Pictures, "Title lyrics.png"); multi-page saves write `name-page-1.png` … beside it. **Copy** puts the image and "Title · Artist" on the clipboard. **Share** opens the Windows share sheet with the image (in memory). Results are toasts.
- **Skins:** `LyricsView` and `ShareCard` are SkinManager components.
- **Tests:** `ytm_lyrics_tests` (model, clock, fill, offset, selection and its contiguity, caps, fit and pages, save paths, golden card, golden mark variants off/text/icon/both over 1:1, 4:5 and 9:16, golden story frames (palette, blurred art, mesh, solid, minimal light over 1:1 and 4:5; 9:16, tall and story off keep their size), tick cost; with `YTM_SCREENSHOT_DIR`, screenshots of the full-screen card at 1280x720 and 1920x1080), `tst_lyrics.qml` (highlight and auto-scroll, manual scroll, unsynced, selection gestures and keyboard, share panel fit/pages/tall, Now Playing hosting), `tst_fullscreen_lyrics.qml` (morph in and out, bars hidden while covering, morph origin, compact player auto-hide and focus, Tab stays in the layer, F11, the window goes full screen and back, mark variants, the story frame on 1:1 and 4:5 and its switch, the card snapshot survives a track change and still copies, closing the editor ends the share flow), `tst_background_toggle.qml` (the background switch below).

## Design decisions

- **The YTM lyrics viewer is not used.** Custom Spotify-style time-synced highlighting.
- **LrcParser:** standard LRC, enhanced word-level `<mm:ss.xx>` tags, offset tags. Verse grouping by blank lines or gaps over 4s. Per-track user offset nudge in ±50ms steps, persisted.
- **LyricsSync:** driven by the audio sample clock, binary search for the active line, word-level fill when available, instrumental-gap indicator.
- **View:** full-screen and side-panel modes with an animated album-palette gradient. Active line bright and scaled, past lines dimmed, upcoming muted. Eased auto-scroll; click a line to seek. Manual scroll pauses auto-scroll and shows a "Back to now" pill. Font-size setting; karaoke word wipe when word timing exists. Lyrics and attribution are rendered as plain text only (`Text.PlainText`, finding M8-07).
- **Share cards:** footer with artwork thumbnail, title, artist and an optional small app mark. Share goes through `IDataTransferManagerInterop`.

## Tasks (from the plan)

- [x] 8.1 Providers chain: YTM timed spike (mobile music client context), LRCLIB, YTM plain, LyricsCache with attribution
- [x] 8.2 LrcParser: LRC + word tags + offset, verse grouping, ±50ms nudge
- [x] 8.3 LyricsSync: sample clock, binary search, word/line fill, gap indicator (engine side)
- [x] 8.4 Lyrics view (QML)
- [x] 8.5 Share mode: selection, templates, aspect ratios, auto-fit, footer
- [x] 8.6 ShareCardRenderer: 3× grab, Save/Copy/Share, golden-image tests

**Exit M8:** on a 30-track set, highlighting stays within ±100ms (by ear and drift-meter); a multi-verse selection saves a PNG and opens the share sheet.

## Open questions (answered)

- **Spike result:** `browse {"browseId": "MPLYt…"}` (the id from the normal `next`) sent as `ANDROID_MUSIC` 7.21.50 (client id 21, Android 14 UA) to `music.youtube.com`, **without** account cookies, returns `contents.elementRenderer.newElement.type.componentType.model.timedLyricsModel.lyricsData.timedLyricsData[]` (`lyricLine`, `cueRange.startTimeMilliseconds`/`endTimeMilliseconds` as strings) and `sourceMessage`. Verified on two popular tracks (5 requests). The answer is ~640 KB. ADR-0041.
- **LRCLIB match tolerance on duration:** ±2 s.
- **Confidence scale and cut-off:** 0..100 as above; accept at once at ≥ 70, keep the best ≥ 40, drop below 40.
- **Where the per-track offset is stored:** `lyrics_offsets.json` in the roaming data folder (hashed keys), separate from the cache.
- ~~Split threshold between "tall layout" and "multiple pages" for long selections.~~ 16 units on a 360-unit card (48 px exported); past it the user picks (ADR-0046).
- **Not yet used:** LRCLIB's newer word-level `lyricsfile` (YAML, `hasWordSync`); enhanced LRC word stamps are supported when a source sends them.
