# Mobile UX (Android)

How Unrecorded works on a phone, a tablet and a foldable. The desktop UI is not squeezed onto the phone: the Android client has its own shell and pages in `app/qml/mobile/` (ADR-0252). It reuses the engine, the C++ bridges and models, the theme engine and the brand (ADR-0263). Read with [QT_UI.md](QT_UI.md) (the desktop UI, whose models these screens reuse), [THEMING_AND_SKINS.md](THEMING_AND_SKINS.md) (tokens and themes), [../PLATFORM_ANDROID.md](../PLATFORM_ANDROID.md) (the native glue behind the gestures, session and haptics) and ROADMAP Phase 14.

Values in this file were read from the sources in [Sources](#sources) on 2026-12-29. A value marked *(unverified)* couldn't be confirmed against an official page and must be checked before it's built.

## Principles

1. **One hand, thumb first.** Everything used while listening sits in the lower half of the screen: the nav bar, the mini player, the transport controls, sheets. The top app bar holds things used rarely (account, settings, search field on the Search tab).
2. **The music never hides.** The mini player is on every screen except full-screen Now Playing and lyrics. Opening anything (a sheet, a page, settings) never stops playback.
3. **Gestures always have a visible twin.** Every swipe (skip, expand, dismiss) has a button or a TalkBack custom action that does the same thing. Nothing important needs a long-press alone.
4. **Android's structure, Unrecorded's look.** We follow Material 3 structure (navigation bar and rail, bottom sheets, predictive back, edge-to-edge, 48 dp touch targets, window size classes) because that's what Android users' hands expect. The look is our own (brand, themes, type, motion character). We don't use the Qt Material style (ADR-0252).
5. **Data and battery are the user's.** Cellular streaming is lower quality by default, downloads are Wi-Fi only by default, and nothing runs in the background except playback and the downloads the user asked for (ADR-0263).
6. **Same speed rules as the desktop.** Optimistic UI (ADR-0039), cached pages first (ADR-0180), no blocking spinners where a skeleton fits, and every animation is short and can be interrupted.

## Navigation

### Top level: three tabs

```mermaid
flowchart TB
    subgraph NAV["Navigation bar (compact) / rail (medium and up)"]
        H["Home"]
        S["Search<br/>(Explore and Charts when empty)"]
        L["Library<br/>(+ Downloads)"]
    end
    H --> SHELF["Shelf → playlist / album / artist"]
    S --> RES["Results → playlist / album / artist / song"]
    S --> EXP["Moods, genres, charts"]
    L --> COL["Playlists · Albums · Artists · Songs · Downloads"]
    COL --> TL["Playlist / album page"]
    MINI["Mini player (above the bar)"] -->|"tap / swipe up"| NP["Now Playing (full screen)"]
    NP -->|"Up next"| QS["Queue sheet"]
    NP -->|"Lyrics"| LY["Lyrics (full screen)"]
    NP -->|"Jam"| JAM["Jam sheet"]
    NP -->|"Devices"| CON["Connect sheet"]
    AV["Avatar (top app bar)"] --> ACC["Account sheet"]
    ACC --> SET["Settings"]
    ACC --> HIS["History and stats"]
    ACC --> THM["Themes"]
    ACC --> LN["Liner Notes"]
    ACC --> JAM
    ACC --> CON
```

Three tabs, not five: Material allows 3 to 5 destinations in a navigation bar ([M3 navigation bar](https://m3.material.io/components/navigation-bar/guidelines)). Fewer, bigger targets suit one-handed use, and the desktop's Explore and Charts are browse surfaces people reach from search on a phone (Spotify merges them into Search; YouTube Music keeps Explore as a tab). Explore content (moods, genres, new releases, charts) is the **Search tab's empty state**, above recent searches. If testing shows people miss Explore, it becomes a fourth tab with no other change.

The Jam and Connect live where the music is: buttons on Now Playing and a status pill above the mini player while a Jam or remote session is active. The account sheet (avatar, top right) also lists them, with Settings, History, Themes and Liner Notes.

### Back and predictive back

- System back pops the in-tab stack, then switches to Home, then leaves the app. Leaving moves the task to the back (Qt 6.12's default, [what's new 6.12](https://doc.qt.io/qt-6/whatsnew612.html)). Playback continues through the media service (ADR-0254).
- Predictive back is on by default at target SDK 36+ ([predictive back](https://developer.android.com/design/ui/mobile/guides/patterns/predictive-back)). Every back destination animates its preview. Pages use the in-app cross-activity style: the current page scales from 100 % to 90 % with the gesture and slides toward the swipe edge. Past 35 % progress it crossfades to the previous page, with the interpolator `(0.1, 0.1, 0, 1)` ([predictive back design](https://developer.android.com/design/ui/mobile/guides/patterns/predictive-back)). Sheets follow the finger down and dismiss. Full-screen Now Playing collapses into the mini player along the gesture.
- Back never stops playback and never discards an unsaved edit without asking (playlist editing confirms).
- Each tab keeps its own back stack. Re-selecting the active tab scrolls to top, then pops to the tab root.

### Edge-to-edge

The app draws behind the status and navigation bars. Edge-to-edge is enforced at target 35, and the opt-out is ignored at 36 ([edge-to-edge](https://developer.android.com/develop/ui/views/layout/edge-to-edge)). QML lays out with `SafeArea` margins ([SafeArea](https://doc.qt.io/qt-6/qml-qtquick-safearea.html)):

- Artwork headers (album, artist, Now Playing) extend under the status bar with a scrim at the top for icon contrast.
- Lists scroll under the bars. The last item clears the nav bar, the mini player and the gesture inset.
- The nav bar's background extends under the gesture navigation area. The gesture handle area never receives our touches.
- Display cutouts: content stays out of `displayCutout` insets in landscape. Artwork may extend into them in portrait.

## Screens

### The shell (compact width)

```
┌──────────────────────────────┐  status bar (transparent, under scrim)
│ Home                    (◐)  │  top app bar 64 dp: title, avatar 40 dp
│                              │
│  shelves / lists             │  scrolls under bars
│                              │
│                              │
│ ┌──────────────────────────┐ │
│ │▣ Title · Artist   ▷  ⏭ │ │  mini player 64 dp, 8 dp inset, 12 dp radius
│ └──────────────────────────┘ │
├──────────────────────────────┤
│   ⌂ Home   ⌕ Search  ▤ Library│  nav bar 80 dp, + gesture inset
└──────────────────────────────┘
```

### Mini player

Docked above the navigation bar on every top-level and detail screen (YouTube Music and Spotify both dock it there).

| Spec | Value |
|---|---|
| Height | 64 dp. Artwork 48 dp with an 8 dp radius |
| Placement | 8 dp from the screen sides, 8 dp above the nav bar; corner radius 12 dp; `Surface` raised and solid |
| Content | artwork, title (Title Small), artist (Body Small, secondary), play/pause, next. Download and Jam badges inline |
| Progress | 2 dp line along the bottom edge, not interactive (seeking is on Now Playing) |
| Tap | expands to Now Playing |
| Swipe up | expands with the finger; release above 30 % or a fling up completes it (spring, damping 0.9, stiffness 700) |
| Swipe left / right | next / previous track. The art and text follow the finger, then snap; YouTube Music does the same ([9to5Google 2024](https://9to5google.com/2024/06/08/youtube-music-swipe-gesture)) |
| Swipe down | when paused, dismisses the mini player and clears the queue, with an Undo snackbar for 5 s (YouTube Music's dismiss, [9to5Google 2023](https://9to5google.com/2023/07/13/youtube-music-dismiss-queue/)). While playing, it does nothing |
| Long press | the track's context sheet |
| TalkBack | one node: "Now playing: title by artist. Double-tap to open player". Custom actions: Play/Pause, Next, Previous, Open queue, Dismiss |

The Jam or Connect pill (32 dp high, full width minus 16 dp) docks above the mini player while a session is active: "Jam with 3 people", or "Playing on Living-room PC". Tap opens the sheet.

### Now Playing (full screen)

```
┌──────────────────────────────┐
│ ⌄            Song · Video  ⋮ │  collapse, segmented Song/Video (fallback only), menu
│                              │
│      ┌──────────────────┐    │
│      │                  │    │  artwork: width − 48 dp, square, 16 dp radius
│      │     artwork      │    │  horizontal swipe = skip
│      │                  │    │
│      └──────────────────┘    │
│ Title                    ♡ 👎│  Title Large / Body Large; like, dislike
│ Artist                       │
│ ━━━━━━━━━━●───────────────── │  seek bar, 48 dp touch height
│ 1:12                    3:45 │
│   ⤮     ⏮     ( ▶ )     ⏭    ↻│  play 72 dp; others 48 dp
│                              │
│ ⧉ Devices   ☰ Up next   ♪ Lyrics│  bottom row: Connect, queue, lyrics; Jam in ⋮ and as a chip
└──────────────────────────────┘
```

- Background: the palette tint from `PaletteExtractor` (as on desktop). The visualizer is off on mobile (ADR-0262).
- Swipe down anywhere outside the seek bar collapses to the mini player (it follows the finger). Back does the same.
- Swipe up from the bottom row, or tap **Up next**, opens the queue sheet.
- The seek bar shows the time under the finger while dragging, with a 10 ms tick haptic every 10 s of travel (see [Haptics](#haptics)).
- Like toggles with an optimistic fill and a confirm haptic. Repeat and shuffle cycle in place.
- Landscape (compact height): the artwork sits on the left half and the controls on the right. The queue and lyrics become a side pane on medium and expanded widths ([Large screens](#tablets-foldables-and-landscape)).

### Queue (bottom sheet)

A modal bottom sheet, expandable to full height, matching M3 bottom sheet specs ([M3 bottom sheets](https://m3.material.io/components/bottom-sheets/specs)):

- 28 dp top corners, a drag handle with a 48 dp touch area, and a maximum width of 640 dp (centred on larger screens).
- Opens at half height. Dragging up expands it to full height; dragging down or back dismisses it.
- Each row: artwork 40 dp, title and artist, and a 48 dp drag handle on the right. Long-press on the handle, or press and drag it, reorders the row (the desktop's `DragReorder` logic; the haptic `GESTURE_START` fires when the drag begins).
- Swiping a row left removes it, with an Undo snackbar.
- The header shows "Up next", the radio or autoplay state, a **Save as playlist** button and a **Clear** button.
- TalkBack: per-row custom actions Move up, Move down, Remove, Play next. Drag isn't needed.

### Long-press menus are sheets

Every context menu on mobile is a bottom sheet, not a popup menu. Long-press a row, or tap its ⋮ button (48 dp, always visible on rows: long-press alone isn't discoverable). The sheet has a header with the artwork, title and subtitle, then actions as 56 dp list items with icons:

Play next · Add to queue · Add to playlist · Download / Remove download · Go to album · Go to artist · Start radio · Share · Like/Unlike · Remove from playlist (when owned) · Liner Notes.

The action list is the same one the desktop uses: the entries of `TrackMenu` and `CardMenu` (QT_UI.md "Context menus (7.11)"), read through `MenuItem.shown` and `destructive` (ADR-0283). Only the presentation differs. Destructive actions are last and coloured with `danger`, and the sheet closes on selection.

### Home, Search and Library

| Screen | Layout on compact width |
|---|---|
| **Home** | vertical list of shelves; each shelf is a horizontal carousel of 152 dp cards (artwork 152 dp, 2 lines of text), "Quick picks" as a 4-row grid of song rows paged horizontally. Pull to refresh |
| **Search** | search field in the top app bar (focus raises the keyboard; Enter or a suggestion submits). Empty state: recent searches (swipe to remove), then Explore: moods and genres as 2-column chips, new releases and charts carousels. Results: filter chips (Songs, Albums, Artists, Playlists, Videos) under the field, then the top result card and lists |
| **Library** | chips at top: Playlists · Albums · Artists · Songs · Downloads; sort and grid/list toggle in a row under them; liked songs and Downloads pinned first. "New playlist" as a small FAB-style button at the bottom right, above the mini player |
| **Playlist / album** | collapsing header: artwork 240 dp centred, title, owner, counts, then a row of Play (filled, 56 dp), Shuffle, Download, ⋮. Track rows 64 dp. Header collapses into the top app bar title on scroll |
| **Artist** | full-bleed artwork header (16:9 to 1:1 depending on width) with a scrim, name in Headline Medium, Subscribe and Shuffle/Radio, then sections (top songs 5 rows + "Show all", albums, singles, videos, related) |

Pull to refresh on Home, Library and the playlist/album/artist pages: the cached page shows at once (ADR-0180). Pulling re-fetches it, and the diff animates in as on desktop (`ListDiff`).

### Lyrics (full screen)

- Synced lyrics scroll with the active line at 35 % from the top, in Headline Small (24 sp). Past and future lines are dimmed.
- **Tap a line to seek** to its timestamp (Apple Music does this, [Apple HT204459](https://support.apple.com/HT204459)). After a manual scroll, auto-scroll pauses and a "Back to current line" chip appears.
- Plain (unsynced) lyrics scroll freely.
- Long-press a line, or use ⋮ → Share, to open the share-card flow (ADR-0044 to ADR-0046). It picks 1 to 4 lines, renders the 9:16 story card with `ShareCardRenderer`, and hands the PNG to the Android share sheet (`ACTION_SEND` with a `FileProvider` URI, [PLATFORM_ANDROID.md](../PLATFORM_ANDROID.md)).
- The screen stays on (`FLAG_KEEP_SCREEN_ON`) while lyrics are open and playing. The ambient backdrop drifts only when animations are on and Battery Saver is off.
- On medium and expanded widths, lyrics sit in the supporting pane beside Now Playing.

### Sleep timer

Every major player has one: YouTube Music ([9to5Google 2023](https://9to5google.com/2023/04/27/youtube-music-sleep-timer-rolling-out/)), Spotify ([9to5Google 2019](https://9to5google.com/2019/05/27/spotify-sleep-timer-android/)), Apple Music ([9to5Google 2022](https://9to5google.com/2022/05/03/apple-music-sleep-timer/)). Now Playing ⋮ → Sleep timer opens a sheet with 5, 10, 15, 30, 45 and 60 minutes, "End of track" and a custom duration. While a timer is running, a moon glyph with the remaining time shows under the title and artist; tapping it opens the sheet. The volume fades out over the last 10 s. This is a new engine feature (Engine API v22, ROADMAP 14.8.3, ADR-0344 to ADR-0346). The desktop gets it too: a moon in the player bar with the time left next to it.

### Offline and downloads

- **Download** from the context sheet or the playlist/album header. A per-item state ring shows: queued, downloading with %, downloaded, or failed (tap to retry).
- **Library → Downloads** lists downloaded songs, albums and playlists with the space used, plus a **Smart downloads** switch (later; not M14).
- **Settings → Downloads**: Wi-Fi only (on by default, like Spotify's "Download using cellular" off by default, [Spotify listen offline](https://support.spotify.com/us/article/listen-offline/)), download quality (Normal 128k / High 256k), storage used and a **Remove all downloads** button.
- Downloads use the engine's encrypted audio cache and the sequential download worker (ADR-0015, ADR-0023, ADR-0029, ADR-0240). Long downloads run as user-initiated data transfer jobs ([PLATFORM_ANDROID.md](../PLATFORM_ANDROID.md)), with a progress notification while running. A download that was cut off continues where it stopped.
- **Offline mode:** without a connection a banner says "You're offline. Downloaded music still plays.", Library lists Downloads first and opens on it, and songs that are neither downloaded nor cached are dimmed and say "Not available offline" when tapped (ADR-0358).
- Premium-only. Downloads follow the same entitlement as on desktop. Free accounts don't see the Download action.

## Data, battery and quality

### Network-aware quality (ADR-0263)

YouTube Music separates Wi-Fi and mobile quality ([YouTube Music audio quality](https://support.google.com/youtubemusic/answer/9076559), [streaming quality on mobile](https://support.google.com/youtubemusic/answer/6313535)), and so does Spotify ([Spotify audio quality](https://support.spotify.com/us/article/audio-quality/)). We do the same.

| Setting | Wi-Fi / unmetered default | Mobile / metered default | Options |
|---|---|---|---|
| Streaming quality | Auto (up to 256k, itag 141) | Normal (128k, itag 140) | Low (48k, itag 139) · Normal · High · Auto |
| Prefetch next 2 tracks | on | off | on/off per network |
| Downloads | allowed | off | "Download using mobile data" switch |
| Artwork size | full | reduced (≤ 544 px) | follows Data Saver |
| Lyrics, Liner Notes fetch | on | on (small) | n/a |

Approximate data per hour of audio at constant bitrate, before container overhead:

| Quality | kbit/s | MB per hour |
|---|---|---|
| Low (139) | 48 | ≈ 22 |
| Normal (140) | 128 | ≈ 58 |
| High (141) | 256 | ≈ 115 |

When Android's **Data Saver** restricts us (`ConnectivityManager.getRestrictBackgroundStatus()`), there is no prefetch or background fetch on metered networks, and quality caps at Normal unless the user overrode it ([Data Saver](https://developer.android.com/develop/connectivity/network-ops/data-saver)). Network kind comes from `NetworkCapabilities` (`NOT_METERED`) through the platform layer, not from guessing by transport type.

### Battery budget

| Budget | Target | How it's measured (14.9) |
|---|---|---|
| Screen-off streaming, 1 h, Wi-Fi | within ±10 % of the YouTube Music app on the same device and song list | `dumpsys batterystats` per-UID estimate, 3 runs |
| Screen-off playing downloaded music, 1 h | ≤ the streaming figure − 20 % | same |
| Idle, app in background, not playing | no wakeups from us; no jobs except scheduled downloads | `dumpsys batterystats` wakelocks and jobs, Doze check |
| Lyrics on screen | one 60 fps scroll only while a line changes; idle otherwise | frame stats |

The rules that get there:

- Wake locks only while Playing or Buffering (ADR-0254).
- Prefetch whole tracks in one burst rather than trickling, so the radio can sleep.
- No polling: the library is fetched on open or on pull, and no sync timers run in the background.
- Respect Doze and App Standby ([Doze](https://developer.android.com/training/monitoring-device-state/doze-standby)).
- The visualizer is off.
- Under Battery Saver, ambient animations stop and motion drops to the minimum.

### Performance budget

| Budget | Target on the reference mid-range phone |
|---|---|
| Cold start to first frame (splash → shell) | < 1 s; gate in ADR-0252 is 1.2 s |
| Cold start to cached Home | < 2 s |
| Tap play to sound (cached player JS) | < 1.5 s on Wi-Fi |
| Scrolling | no dropped frames at 60 Hz in Home and a 500-track playlist, < 5 % janky at 120 Hz |
| APK (arm64-v8a) | < 30 MB; gate 35 MB |
| Memory, foreground, playing | < 250 MB PSS for the app process; jsbox not resident when idle (ADR-0255) |

## Gestures and the thumb zone

On a 6 to 7 inch phone held in one hand, the bottom third of the screen is easy to reach, the middle is reachable, and the top corners are a stretch. So:

- Primary actions sit in the bottom third: the nav bar, the mini player, the Now Playing transport, sheet actions, and the Play/Shuffle row on collection pages (it scrolls up but starts low on short headers).
- The top app bar holds only rare or safe actions: the avatar, the search field (which raises the keyboard, so typing is low anyway), and a page's ⋮ menu.
- Sheets open from the bottom with their primary action near the bottom edge.
- Destructive actions are never in the easiest zone without an Undo.

| Gesture | Where | Same as |
|---|---|---|
| Swipe left/right | mini player, Now Playing artwork | Next / Previous buttons |
| Swipe up | mini player | tap mini player |
| Swipe down | Now Playing, sheets, lyrics | collapse button ⌄, back |
| Swipe down (paused) | mini player | context sheet → Close player |
| Swipe left | queue row, recent search | Remove in its context sheet, with Undo |
| Long press | any row or card | its ⋮ button |
| Pull down | Home, Library, collection pages | ⋮ → Refresh (and TalkBack action) |
| Drag handle | queue row, owned-playlist row (edit mode) | Move up / Move down actions |

Gestures avoid the system edges: no horizontal swipe starts within 24 dp of the left or right edge (system back), and no vertical swipe starts in the bottom gesture inset.

## Haptics

Haptics are short, sparing and tied to a user action. We follow [Android haptics principles](https://developer.android.com/develop/ui/views/haptics/haptics-principles): clear and crisp, never buzzy, and never on passive events such as a track change. Qt has no haptics API for phones, so a JNI `AndroidUi.perform(kind)` calls `View.performHapticFeedback` with `HapticFeedbackConstants`. That respects the user's system touch-feedback setting.

| Event | Constant | Fallback |
|---|---|---|
| Like / unlike, download started, added to queue | `CONFIRM` (API 30) | `VIRTUAL_KEY` |
| Long press opening a context sheet | `LONG_PRESS` | n/a |
| Queue drag start / drop | `GESTURE_START` / `GESTURE_END` (API 30) | `CLOCK_TICK` |
| Seek drag, every 10 s step; lyrics line snap | `SEGMENT_TICK` *(API 34, unverified)* | `CLOCK_TICK` |
| Toggle switches (shuffle, repeat, settings) | `TOGGLE_ON` / `TOGGLE_OFF` *(API 34, unverified)* | `CONTEXT_CLICK` |
| An action failed (offline, not allowed) | `REJECT` (API 30) | none |

There's a switch in Settings → Accessibility → Haptic feedback (on by default). Haptics are off while TalkBack's own feedback is on.

## Motion

Same character as the desktop (QT_UI.md "Design language and motion"): short, interruptible, never decorative for its own sake. On mobile the durations move toward Material 3's ranges ([M3 easing and duration tokens](https://m3.material.io/styles/motion/easing-and-duration/tokens-specs)): short 50–200 ms, medium 250–400 ms, long 450–600 ms. Gesture-driven transitions use springs so a release continues the finger's velocity.

| Token | Desktop default | Mobile default | Easing / spring |
|---|---|---|---|
| `fast` | 120 | 100 | standard `(0.2, 0, 0, 1)` |
| `normal` | 200 | 250 | standard |
| `slow` | 320 | 400 | emphasized decelerate `(0.05, 0.7, 0.1, 1)` |
| `page` | 220 | 300 | enter: emphasized decelerate; exit: emphasized accelerate `(0.3, 0, 0.8, 0.15)` |
| `panel` (sheet, Now Playing expand) | 260 | 350 | spring: damping 0.9, stiffness 700 (M3 "default spatial") when released from a drag |
| `list` | 180 | 200 | standard |
| `shimmer`, `spinner`, `ambient`, `splash` | unchanged | unchanged | n/a |

Fast gestures (mini player swipe-skip snap) use damping 0.9 / stiffness 1400 ("fast spatial"). Colour and opacity changes use damping 1.0 / stiffness 1600 ("default effects"). These spring values are from M3 Expressive's motion tokens ([M3 Expressive](https://developer.android.com/develop/ui/compose/designsystems/material3-expressive)).

**Reduced motion.** When Android's "Remove animations" is on (`Settings.Global.ANIMATOR_DURATION_SCALE` = 0), `Theme.motion` returns 0 for every token, the same as the desktop's Windows "Animation effects" switch. Any other system scale multiplies our durations too. The in-app Animations switch and speed stay. The test rule "no duration literal in QML" applies to the mobile QML.

## Typography, spacing and size specs

Our tokens keep their names. Mobile sets the sizes in sp (text) and dp (everything else), following the M3 type scale ([M3 type scale tokens](https://m3.material.io/styles/typography/type-scale-tokens)). The font stays the system UI font (Roboto or the OEM font; ADR-0019's "system font" rule).

| Our role | Used for | Mobile size / line height (sp) | Weight |
|---|---|---|---|
| `display` | artist name on header (expanded) | 36 / 44 | Bold |
| `headline` | page titles, Now Playing title on tablets | 28 / 36 | Bold |
| `headlineSmall` | lyrics active line, collapsed page title | 24 / 32 | SemiBold |
| `title` | Now Playing title, section headers | 22 / 28 | SemiBold |
| `titleSmall` | row titles, mini player title | 16 / 24 | Medium |
| `body` | descriptions, settings | 14 / 20 | Regular |
| `caption` | artist/subtitle on rows, times | 12 / 16 | Regular |
| `label` | chips, nav bar labels, buttons | 12 / 16 (nav), 14 / 20 (buttons) | Medium |

| Element | Size (dp) |
|---|---|
| Minimum touch target | 48 × 48, for everything tappable ([Android touch targets](https://support.google.com/accessibility/android/answer/7101858)) |
| Navigation bar | 80 high (M3 baseline; 64 in M3 Expressive), indicator 64 × 32, icon 24 ([M3 navigation bar](https://m3.material.io/components/navigation-bar/specs)) |
| Navigation rail (medium+) | 80 wide (96 in Expressive) |
| Top app bar | 64 (small), up to 152 (large, collapsing) |
| Mini player | 64 high, 8 inset, 12 radius |
| List row | 56 (one line), 64 (song row, artwork 48), 72 (two lines + artwork 56) |
| Card (shelf) | 152 artwork, 8 radius; 2 lines below |
| Bottom sheet | 28 top radius, handle 32 × 4 in a 48 touch area, max width 640 ([M3 bottom sheets](https://m3.material.io/components/bottom-sheets/specs)) |
| Screen margins | 16 (compact), 24 (medium), 24 + panes (expanded) |
| Spacing tokens | 4, 8, 12, 16, 24, 32 (the desktop `spacing` tokens, unit dp) |
| Corner radius scale | 4, 8, 12, 16, 28 (from M3's 0–48 scale, [M3 shape](https://m3.material.io/styles/shape/corner-radius-scale)) |
| Play button (Now Playing) | 72; other transport buttons 48 (24 icon) |

## Brand and themes on mobile

Kept:

- The brand, wordmark, icon and colour roles. ADR-0019 holds: no YouTube logos.
- The built-in themes (four dark ones and the light Daylight, ADR-0315) and user JSON themes, including their validation and the contrast check (THEMING_AND_SKINS.md). "Follow the system's dark theme" switches between a light and a dark choice with the phone (ADR-0316).
- The palette tint from artwork, the same `PaletteExtractor` and `Theme` objects, and the token names.

Changed on mobile:

| Area | Desktop | Mobile |
|---|---|---|
| Units | px at Windows scaling | dp/sp; type follows the user's font scale |
| Materials | acrylic and blur for raised surfaces | **solid** raised surfaces (blur costs GPU and battery on phones); a translucent scrim only over artwork |
| Hairlines and shadows | hairline + soft shadow | elevation by tonal colour shift (M3 style) plus a hairline in dark themes; no shadow under the nav bar |
| Motion tokens | desktop defaults | mobile defaults above; themes may still override in range |
| Hover states | fade on hover | none; pressed state is an 8 % state layer plus the dip |
| Extra theme | n/a | **System colours** (Material You): Android 12+ dynamic colour from the wallpaper (the theme is hidden on Android 11), read through JNI ([dynamic colours](https://developer.android.com/develop/ui/views/theming/dynamic-colors)), mapped onto our roles, contrast-checked like any theme (ADR-0263). Not the default: the default stays our dark theme |
| Skins (QML) | user QML skins (ADR-0025) | not supported (ADR-0262); themes only |
| App icon | Windows icon | adaptive icon (foreground + background layers) and a **monochrome** layer for themed icons |
| Splash | in-app startup animation | System splash with the icon (androidx core-splashscreen, so it works on Android 11 too), handed over to the in-app splash with `QAndroidApplication::hideSplashScreen` (Qt 6.10+) |

## Media notification, lock screen and other surfaces

All of these come from the one media session (ADR-0254). The system renders them; we supply metadata, artwork and commands ([media controls](https://developer.android.com/media/implement/surfaces/mobile)).

| Surface | What shows |
|---|---|
| Notification and quick settings | artwork, title, artist, the session's colour from the artwork, seek bar, and up to 5 command slots. The compact view shows 3: **Previous, Play/Pause, Next**. The other slots hold **Like** (custom command, toggled glyph) and **Shuffle** or **Close** |
| Lock screen | the same player, from the session |
| Bluetooth / car head units (AVRCP) | title, artist, album, duration, play state; Next/Previous/Play/Pause |
| Wired headset | single press play/pause, double next, triple previous (the system maps them) |
| Wear OS | the system's media controls, from the session |
| Output switcher | the system's media output picker (we don't build a device picker; ADR-0256) |

- The seek bar appears only when the session reports a duration and `COMMAND_SEEK_IN_CURRENT_MEDIA_ITEM`.
- Live radio without a duration shows no seek bar.
- Tapping the notification opens Now Playing, using an immutable `PendingIntent` to our activity.
- The notification belongs to the media channel ("Playback", low importance, no sound) and doesn't need `POST_NOTIFICATIONS` ([notification permission exemptions](https://developer.android.com/develop/ui/compose/notifications/notification-permission)).

## The Jam and Connect from the phone

On desktop, the phone could only join a Jam through the web join page, or act as a Connect remote through a browser. With the Android client, the phone plays the music itself.

**The Jam:**

- **Host from the phone.** Now Playing → Jam → Start. The sheet shows the join link and its QR code (the same `JamQrCode` rendering), a **Share link** button (Android share sheet), the guest list, and the permissions toggles from ADR-0076.
- **Join from the phone.** Open a Jam link (`https://<jam-host>/j/...` or `unrecorded://jam/...`) to open the app on the join sheet. Without the app, the web join page still works.
- Guests in the app play in sync on their phone's audio, with the desktop's drift correction. Guests on the web page stay remote controls.
- The Jam pill above the mini player shows the session.
- With the screen off, sync keeps working: the media service keeps the process alive (ADR-0254).

**Connect:**

- **The phone as a device.** The phone shows up in the desktop's Connect device list and can be the player: "Play on Pixel 8".
- **The phone as a remote.** Now Playing → Devices opens a sheet listing paired devices. Picking one hands playback over. Local playback stops, and the mini player switches to remote mode with a cast-style glyph and the device name; its controls drive the remote device.
- **Pairing a new device** is a typed 8-character code first. The desktop pairing QR encodes a link, so scanning it with the phone's camera app opens our app on the pairing sheet with the code filled in (the link router). Scanning from inside the app needs the camera permission and is deferred.
- Group and device keys are stored as on desktop, Keystore-wrapped in `no_backup` (ADR-0259).

## Accessibility

Same bar as the desktop (ADR-0057), with Android's tools. Qt 6.12 improved Android accessibility, but known TalkBack issues remain (ADR-0252 gate, risk register). We test every page with TalkBack in 14.6, not at the end.

- **TalkBack:**
  - Every control has an accessible name and role.
  - Rows are single focusable nodes ("Song, title, by artist, 3:45").
  - Gestures have custom actions (`AccessibilityAction`, [accessibility principles](https://developer.android.com/guide/topics/ui/accessibility/principles)): mini player Next, Previous, Open queue, Dismiss; queue rows Move up, Move down, Remove; cards Play, Open, More options.
  - Live regions announce track changes on Now Playing only, never in the background.
  - Focus moves into a sheet when it opens and returns to its origin when it closes.
- **Large fonts.**
  - Android 14's non-linear font scaling goes up to 200 % ([Android 14 features](https://developer.android.com/about/versions/14)). All text in sp.
  - Rows grow in height instead of truncating to one line. Two-line titles wrap.
  - The nav bar hides labels above 150 % only if they'd overflow, and TalkBack still reads them.
  - Test at 100, 130 and 200 %.
- **Contrast.**
  - Every theme passes WCAG AA 4.5:1 for text (the existing theme validator).
  - Text over artwork always has a scrim. The "System colours" theme is checked like any other.
- **Touch targets.** 48 × 48 dp minimum, with spacing so adjacent targets don't overlap.
- **Reduced motion.** See [Motion](#motion).
- **Switch Access and keyboards.**
  - Focus order is logical, and every action is reachable without gestures.
  - External keyboards work: Tab, Enter, Space for play/pause, and media keys through the session.
- **Captions and audio.** Not applicable to audio; music videos in the fallback show YouTube's captions.

## Tablets, foldables and landscape

Layout is driven by window size classes, not device type ([window size classes](https://developer.android.com/develop/ui/compose/layouts/adaptive/use-window-size-classes)). The window can be resized in multi-window and on foldables at any time. At target 36, orientation locks are ignored on displays ≥ 600 dp ([Android 16 behaviour changes](https://developer.android.com/about/versions/16/behavior-changes-16#ignore-orientation)), so every screen supports every orientation.

| Width class | dp | Navigation | Layout |
|---|---|---|---|
| Compact | < 600 | bottom nav bar, mini player above it | single pane; Now Playing full screen; queue/lyrics as sheets / full screen |
| Medium | 600–839 | navigation rail on the left (80 dp) | single pane with wider grids; Now Playing full screen with **queue or lyrics in a 360 dp supporting pane** in landscape |
| Expanded | 840–1199 | navigation rail | **list-detail** for Library (list 360 dp + detail); Now Playing as a full screen with a supporting pane (queue / lyrics tabs) |
| Large / extra-large | 1200–1599 / ≥ 1600 | rail with labels (or expanded rail) | as expanded, wider content max 1040 dp centred; mini player becomes a **player bar** across the bottom (desktop-like) |

- **Compact height** (landscape phone, < 480 dp high): the nav bar stays at the bottom. Now Playing switches to the side-by-side layout (artwork left, controls right), and sheets open at full height.
- **Foldables:**
  - Unfolding moves from compact to medium or expanded without losing state (scroll position, sheet state, playback).
  - Tabletop posture (half-folded, hinge horizontal) puts the artwork above the fold and the controls below. This needs `WindowLayoutInfo` through JNI and is **later** (not M14), because of Qt's open foldable issues (QTBUG-126122, -132169).
- **Multi-window and desktop windowing** (Android 16+): the layout follows the window's size class, and playback continues while the window is unfocused.

## Every desktop page, mapped

| Desktop page / surface | Mobile screen | Notes |
|---|---|---|
| Sidebar | navigation bar (compact) / rail (medium+) | 3 destinations; playlists move into Library |
| Title bar, window buttons | system status bar; top app bar | n/a on Android |
| Home (`ShelfPage`) | **Home** tab | shelves as carousels; Quick picks as paged grid |
| Explore (`ExplorePage`) | **Search** tab empty state | moods/genres chips, new releases |
| Charts (`ChartsPage`) | Search empty state → Charts | full page on tap |
| Search (`SearchPage`, `SearchSuggestions`) | **Search** tab | suggestions under the field; filter chips |
| Library (`LibraryPage`) | **Library** tab | chips per kind; Downloads added |
| Playlist / album (`TrackListPage`) | collection page | collapsing header; edit mode for owned playlists with drag handles |
| Artist (`ArtistPage`) | artist page | full-bleed header |
| Player bar (`PlayerBar`) | **mini player** (compact/medium), player bar (large) | swipe gestures |
| Now Playing | full-screen Now Playing | swipe down to collapse |
| Queue drawer | **queue bottom sheet** / supporting pane | |
| Lyrics view | full-screen lyrics / supporting pane | tap to seek |
| Share-card dialog | share flow → Android share sheet | `ShareCardRenderer` reused |
| Context menus | **bottom sheets** | same `ContextMenuModel` |
| Account menu (`AccountMenu`) | **account sheet** from the avatar | account switching (1.7.3) inside |
| Settings (`SettingsPage`) | Settings (full-screen pages, grouped list) | desktop-only sections hidden (ADR-0262); new: Data and downloads, Haptics |
| Themes (`ThemesPage`) | Themes (from account sheet) | import from file via the system picker; no skins |
| History (`HistoryPage`) | History and stats (account sheet) | charts reflow to one column |
| Liner Notes (`LinerNotesPage`, card) | Liner Notes (from a track's sheet or account sheet) | without the AI narrative (ADR-0262) |
| Jam panel | **Jam sheet** + pill | host and join on the phone |
| Connect devices panel | **Devices sheet** + pill | phone can play |
| Assistant / AI pages (`AssistantPage`, `AiPage`) | not in M14 | deferred (ADR-0262) |
| Migrate & sync (`MigratePage`) | not in M14 | deferred; do it on the desktop |
| Mini player window, tray, taskbar, hotkeys, Discord | none | dropped (ADR-0262); the notification and lock screen replace the tray and mini player |
| Visualizer background | none | deferred (ADR-0262) |
| Startup splash | system splash → in-app splash | |
| Sign-in (WebView2 window) | `LoginActivity` (full-screen WebView) | ADR-0258 |
| Banners, toasts, error UX (7.14) | snackbars above the mini player; banners under the top app bar | same messages |
| Onboarding guide (`GuideStep`) | 3-step first-run on phone (sign in, data settings, notification/battery tips) | |

```mermaid
flowchart LR
    START(["Launch"]) --> SPL["System splash"] --> SIGNED{"Signed in?"}
    SIGNED -->|no| ONB["First run: sign in · data choices"] --> LOGIN["LoginActivity (WebView)"] --> HOME
    SIGNED -->|yes| HOME["Home"]
    HOME <--> SEARCH["Search / Explore"]
    HOME <--> LIB["Library"]
    SEARCH <--> LIB
    HOME --> COLL["Playlist / album"]
    HOME --> ART["Artist"]
    SEARCH --> COLL
    SEARCH --> ART
    SEARCH --> CHARTS["Charts / mood page"]
    CHARTS --> COLL
    LIB --> COLL
    LIB --> ART
    LIB --> DL["Downloads"]
    ART --> COLL
    COLL --> CTX["Context sheet"]
    ART --> CTX
    CTX --> ADDPL["Add to playlist sheet"]
    CTX --> SHARE["Android share sheet"]
    CTX --> LN["Liner Notes"]
    MINI["Mini player"] --> NP["Now Playing"]
    NP --> Q["Queue sheet"]
    NP --> LY["Lyrics"]
    LY --> CARD["Share card"] --> SHARE
    NP --> JAM["Jam sheet"]
    NP --> DEV["Devices sheet"]
    NP --> SLEEP["Sleep timer sheet"]
    HOME --> ACC["Account sheet"]
    ACC --> SET["Settings"]
    ACC --> HIS["History and stats"]
    ACC --> THM["Themes"]
    ACC --> LN
    ACC --> JAM
    ACC --> DEV
    SET --> SETD["Data and downloads"]
    SET --> SETA["Accounts · sign out"]
    NOTIF(["Notification / lock screen"]) --> NP
    LINK(["Jam / Connect link"]) --> JAM
    LINK --> DEV
```

## Patterns borrowed, and from whom

| Pattern | Seen in | What we take |
|---|---|---|
| Mini player swipe to skip, Cast where Next was | YouTube Music ([9to5Google 2023](https://9to5google.com/2023/05/10/youtube-music-miniplayer-redesign/), [2024](https://9to5google.com/2024/06/08/youtube-music-swipe-gesture)) | swipe to skip; we keep Next (Connect lives on Now Playing) |
| Swipe down to dismiss the player and queue | YouTube Music ([9to5Google 2023](https://9to5google.com/2023/07/13/youtube-music-dismiss-queue/)) | while paused, with Undo |
| Separate Wi-Fi and mobile quality, "Always high" | YouTube Music ([help](https://support.google.com/youtubemusic/answer/6313535)) | per-network quality |
| Downloads off on cellular by default, Data Saver | Spotify ([offline](https://support.spotify.com/us/article/listen-offline/), [data use](https://support.spotify.com/us/article/internet-and-data-usage/)) | Wi-Fi-only default |
| Jam by link and QR | Spotify ([Jam](https://support.spotify.com/us/article/jam/)) | our Jam already does this; now hostable from the phone |
| Tap a lyric line to seek | Apple Music ([HT204459](https://support.apple.com/HT204459)) | tap to seek |
| Full-screen lyrics with share | Spotify ([lyrics](https://support.spotify.com/us/article/lyrics/)), Apple Music | share cards |
| Sleep timer | all three (links above) | new engine feature |

We don't copy their look, icons or wording.

## As built (14.5, 2026-12-30)

The shell and components run today on the desktop (`ytm-mobile-preview`, ADR-0285) with made-up content. The Android backend of `MobilePlatform` and the real pages (14.6) come later. Files are in `app/qml/mobile/`.

| Area | Components | Notes |
|---|---|---|
| Tokens (14.5.1) | `MTokens`, `MText` | sp type scale with a non-linear curve above 100 % (26 sp for body 14 at 200 %); size classes compact < 600 ≤ medium < 840 ≤ expanded < 1200 ≤ large < 1600 ≤ extra large; `Theme.motion` mobile defaults (ADR-0280) |
| Shell (14.5.2) | `MShell`, `MNavigator`, `MPageStack`, `MTopAppBar`, `MNavBar`, `MNavRail`, `MPage` | bar on compact; rail on medium and up, and on any window under 480 dp tall (landscape phones); insets = max(`MobilePlatform`, `SafeArea`); pages capped at 1040 dp and centred; the top bar tints when the page scrolls; detail pages show their title in the bar only once scrolled |
| Back (14.5.3) | `MShell.goBack`, `MOverlays` | Back and Esc: overlay, tab stack, Home, `moveTaskToBack` (ADR-0284); predictive back drives sheets, Now Playing and the page preview |
| Components (14.5.4) | `MBottomSheet`, `MContextSheet`, `MMenuHost`, `MListRow` (56/64/72), `MCard`, `MChip`, `MSnackbar`, `MPullToRefresh`, `MSwipeRow`, `MSegmented`, `MSwitch`, `MButton`, `MIconButton`, `MArtwork`, `MStateLayer` | sheets: half and full detents, drag by handle or content edge, fling, scrim, 640 dp max, focus in and back out; snackbar 4 s, 5 s with an action, 10 s with TalkBack on, one at a time; swipe to remove only on lists the user owns |
| Player (14.5.5) | `MMiniPlayer`, `MNowPlaying`, `MSessionPill`, `MPlayerSource` | 64 dp docked; tap or swipe up opens Now Playing, swipe left/right skips, swipe down dismisses with Undo; every gesture is also an `a11yActions` entry |
| Accessibility (14.5.6) | all | names and roles on every control; `a11yActions` (ADR-0283); 48 dp minimum hit area (tested at 100 % and 200 %); reduced motion from the animator scale; haptics through `MobilePlatform.haptic` |

Placeholder pages until 14.6: `MLibraryPage`, `MDetailPage` (album, playlist, artist, results), `MSettingsPage`, plus `MAccountSheet` and `MThemeSheet`. Home and Search are built (below).

## As built (14.6.1 Home, 14.6.2 Search, 2026-12-30)

The pages run on the real page models. In the preview and the QML tests made-up fixture pages answer them (`PageFixtures`, `tests/fixtures/mobile/pages.json`, ADR-0300); nothing reaches the network.

| Page | Components | Notes |
|---|---|---|
| Shelf lists | `MShelvesView`, `MShelfRow`, `MQuickPicks` | one list for every shelf page (ADR-0301): cached first, a skeleton only for a page never seen, background refresh as a diff (fade and slide on `Theme.motion.list`, instant with reduced motion), pull to refresh plus a "Refresh" action, the next shelves load a screen before the end, a failed first load shows the message and Try again. Song shelves are paged columns of four rows (the next column peeks in; "Next page"/"Previous page" actions); mood shelves are tiles (2 columns compact, 3 medium, 4 wider); Explore's entry buttons are chips; everything else is a card carousel |
| Home (14.6.1) | `MHomePage` | mood chips across the top filter the page in place (a second tap clears); shelves dim while a chip's page loads; tapping a song plays its shelf from that song |
| Search (14.6.2) | `MSearchPage`, `MSearchField` | pinned field, keyboard action key "Search" (ADR-0302). Empty: recent searches (tap to search; X, swipe or the TalkBack action removes one, with Undo; Clear all with Undo), then Explore (New releases, Charts, Moods & genres, mood tiles, new albums, trending). Typing: matching recent searches, suggestions and library songs, with live results 600 ms after the last key (2+ characters, not recorded as recent). Enter, a suggestion or a recent search: search now, record it, hide the keyboard; scrolling also hides it. Results: chips (All + kinds), top result, four songs and "Show all" (picks the Songs chip), carousels; a filtered kind is a full list. No results says so. X empties the field and keeps the keyboard; Back clears the search before leaving the tab |
| Browse and charts | `MBrowsePage` | moods, genres, New releases and shelf "More" targets; Charts with a country chip that opens a sheet of countries (ADR-0304) |
| Font | `Theme.fontFamily` | never empty: the phone's "system font" resolves to the platform's UI family (ADR-0303); an empty family made Qt pick a bitmap font that drew "…" as a bar |

Preview scenarios: `home`, `home-chip`, `scrolled`, `search`, `search-typing`, `search-results`, `search-filtered`, `search-none`, `charts`, `moods`.

### As built: Now Playing, the queue sheet and lyrics (14.6.5, 2026-12-30)

| Area | Components | Notes |
|---|---|---|
| Now Playing | `MNowPlaying`, `MSeekBar`, `MUpNextPeek`, `MLyricsCard` | portrait: pill, artwork (swipe left/right skips; slides out and back in), title with like / dislike, seek bar, shuffle / previous / play / next / repeat, a lyrics card, and the "Up next" strip at the foot; landscape (wider than tall, under 480 dp): artwork left, controls right, "Up next" and "Lyrics" buttons (ADR-0310); any downward swipe collapses unless the body has to scroll (200 % fonts), the top bar always; background wash from `PaletteExtractor`, else the track tint, else the accent; "Playing from …" in the top bar opens the context; the Jam / Connect pill opens the Jam or Devices page; a new track is announced to TalkBack while open |
| Seek bar | `MSeekBar` | 48 dp touch strip, 4 dp track that thickens while held, a time bubble over the thumb, seeks on release, a tick haptic every 10 s; elapsed and "−remaining" under it; a Slider to TalkBack (±10 s) and keys (arrows ±5 s, Page Up/Down ±30 s) |
| Queue sheet | `MQueueSheet`, `MQueueRow` | half / full bottom sheet over Now Playing or the mini player; "Up next" heading, Clear (with Undo), "Playing from …" link; rows: tap plays, long press opens the track sheet, 48 dp handle drags to reorder (others slide aside, the list scrolls at the edges), swipe left removes with Undo (not the playing row); row actions for TalkBack and Ctrl+Up / Ctrl+Down / Delete (ADR-0311) |
| Lyrics | `MLyricsScreen`, `MLyricsCard` | full screen over Now Playing; headlineSmall lines that wrap; synced lyrics follow the playhead with the active line at 35 % height, tap (or TalkBack press, Enter) a line to seek, scrolling by hand shows "Back to current line"; plain lyrics as the same big text; loading skeleton, "No lyrics" and Retry; reduced motion jumps instead of scrolling; swipe down or Back closes it (ADR-0312) |
| Snackbars | `MShell` | float above the dock, or above the gesture bar when a player layer or sheet is up, so Undo shows over the queue |

Not yet: "Save queue as playlist" in the sheet, keep-screen-on while lyrics show (needs the Android backend), word-by-word fill on the phone, Connect remote-mode controls in the phone transport, and the lyrics share card (14.8).
Placeholder pages until 14.6: `MHomePage`, `MSearchPage` (with `MSearchField`), `MDetailPage` (now only what has no page yet: results, charts, Jam, devices), `MSettingsPage`, plus `MAccountSheet` and `MThemeSheet`.

## As built (14.6.3, 14.6.4, 2026-12-30)

The Library, playlist / album, artist and "See all" pages and the Add to playlist sheet read the real models. The preview and the QML tests (`tst_mobile_pages.qml`) run them on our own made-up fixtures (`MLibraryFixtures`) through stand-in models of the same shape (ADR-0305).

```mermaid
flowchart LR
    Lib[MLibraryPage] -- row --> Coll[MCollectionPage<br/>album / playlist]
    Lib -- artist row --> Art[MArtistPage]
    Coll -- album artist --> Art
    Art -- "See all (albums, singles)" --> All[MSeeAllPage<br/>browse route]
    Art -- "See all (top songs)" --> Coll
    Art -- card --> Coll
    Lib -- New playlist --> Sheet[MAddToPlaylistSheet]
    Menu["⋮ Add to playlist"] --> Sheet
    Sheet -- "snackbar: View" --> Coll
```

| Area | Files | As built |
|---|---|---|
| Library (14.6.3) | `MLibraryPage`, `MOptionSheet`, `MEmptyState` | Chips pick one section: Playlists, Songs, Albums, Artists, Subscriptions, Downloads. The page opens on `library.default_tab`. Below the chips: Sort (a sheet; the keys depend on the section), the count, and the list/grid toggle, kept in `library.layout`. Songs and Downloads are always rows, with Play and Shuffle. Playlists starts with a pinned Downloads row. New playlist is an extended button above the mini player. Pull to refresh syncs. Signed-out and empty states each have one action (ADR-0308). |
| Downloads | `MLibraryPage` | Lists `Actions.downloads` (the cache inventory): count, total size, Play and Shuffle. Swiping a song away (or the row's Remove download action) hides it with Undo and releases it once the Undo window has passed (ADR-0306). Above them, while something is unfinished: "Downloading 2 of 12", "3 waiting for Wi-Fi" or "1 download failed" with Cancel all or Retry all, and the next 20 songs of the queue with their rings (14.7.2). |
| Song rows (14.7.2, 14.7.3) | `MListRow.trackId`, `MDownloadRing`, `MOffline` | An empty ring waits, a filling ring shows the percentage, a mark means downloaded, a red warning takes a tap to retry (48 dp). TalkBack hears the state as part of the row. Offline, a song that isn't here is at 50 % and a tap says so; ⋮ still works. |
| Playlist / album | `MCollectionPage`, `MPlaylistEditSheet`, `MSkeletonRows` | The artwork (up to 240 dp, at most 42 % of the height) lags behind the scroll, then shrinks and fades. Pulling past the top stretches it, and reduced motion turns both effects off. Below it: the title, the owner (an album's artist opens their page), and the type, year, songs, length and privacy. A long description gets More. Play and Shuffle sit side by side and stack at large font sizes. Then Download, Radio, Edit (your playlists) and ⋮. Album rows are numbered, and the playing song shows an equaliser. The bar shows the title once the header's title has scrolled away (ADR-0307). In landscape (600 dp wide and wider than tall) the artwork moves to the left of the title, meta and buttons, so Play is in view without scrolling. Below the songs: "More by" shelves. Loading shows skeleton rows. A long playlist shows how far it has loaded, with Retry. |
| Editing your playlists | `MCollectionPage`, `DragReorder` | Swipe a song left to remove it. Undo is offered, and the edit is sent after the Undo window (ADR-0306). Edit shows 48 dp drag handles (a ghost row follows the finger, other rows make room, and the list scrolls at the edges), plus Name and privacy (a sheet: name field and Private / Unlisted / Public chips). Every row's actions are Move up, Move down, Remove from playlist and More options, the TalkBack route for each gesture, and moves via actions confirm their new position in a snackbar. Reordering is refused while a filter is active (the model's rule). |
| Artist (14.6.4) | `MArtistPage` | Immersive (ADR-0307): the picture goes under the status bar and the clear top bar. It takes up to 55 % of the height on a portrait phone, or a 16:9 band in landscape and from medium width up. It moves at half speed as you scroll and stretches when pulled. A background-coloured fade keeps Back and the status bar readable, and the name sits on the picture's lower edge. Then the audience, Play (the top songs in order, or the shuffle mix), Radio and Subscribe (a toggle), and About with More. Shelves: top songs as five rows; albums, singles and videos as card rows; similar artists as round cards. Each shelf with a page says "See all". |
| See all | `MSeeAllPage` | The phone's `browse` route (`Router.openMore` sends an artist's albums or singles here; a playlist, album or artist id goes to its own page). A grid of cards, at least two across, or song rows. |
| Add to playlist | `MAddToPlaylistSheet` (in `MMenuHost`) | Replaces the desktop dialog on the phone (ADR-0309). Shows a New playlist row (it opens a name field with Create in place), then your playlists. If some songs are already in the chosen playlist, the sheet asks (Add only new / Add anyway / Cancel). On add, the sheet closes and a snackbar says "Added to …" with View. Signed out, it offers Sign in. |

Not built yet: a filter field on the Library (the Search tab and the desktop's `LibraryModel.filter` cover it); `a11yActions` reach TalkBack only once the JNI backend publishes them (ADR-0283); the real app (`Main.qml`) doesn't load `MShell` yet, so it must pass `demo: null` when it does.

## As built (14.6.6 Settings, 14.6.8 error UX, 2026-12-30)

Runs on the desktop in `ytm-mobile-preview` (scenarios `settings`, `settings-data`, `settings-appearance`, `settings-account`, `settings-playback`, `choice`, `confirm`, `themes-page`, `history`, `liner`, `about`, `offline`) and in `tst_mobile_settings.qml`. ADR-0315 to ADR-0319.

| Area | Files | Notes |
|---|---|---|
| Settings root | `MSettingsPage` | Category rows with a summary of what is set: Account, Playback, Data and downloads, Appearance, Haptics, Jam; then History and stats, Liner Notes, About. Desktop-only sections (AI and MCP, visualizer, Windows, shortcuts, Discord, output device, codec, migration, logs, developer, sidebar, start page, sync interval) are not listed at all (ADR-0262: hidden, not disabled). |
| Category pages | `MSettingsSectionPage` (`route.props.section`) | One full-screen page per category on the tab's stack. Switches apply at once; a choice is a two-line row with the current value that opens `MChoiceSheet` (radio rows: four long options fit at 200 %, which segmented buttons don't); sign out, clear the cache and remove all downloads ask through `MConfirmSheet`. Both sheets live in the shell; pages ask with `choiceRequested(request)` / `confirmRequested(request)`. |
| Data and downloads | same | `playback.quality` (Wi-Fi), `network.mobile_quality` (low/normal/high/auto, default normal), `network.mobile_prefetch` (off), `downloads.wifi_only` (on), `downloads.quality` (normal/high), cache size and clear, remove all downloads. The engine applies them live through the network policy (14.7.1, Engine API v22, ADR-0342 and ADR-0343); "auto" on mobile means the Wi-Fi quality, and `downloads.quality` is used only on the phone. |
| Appearance | same, `MThemesPage` | Themes page, "Follow the system's dark theme", animations and speed (off and greyed when the system's animator scale is 0). Text size follows the phone's font scale. |
| Haptics | same | `mobile.haptics` (on), persisted and applied to `MobilePlatform.hapticsEnabled` at start and live. Silent under TalkBack, as before. |
| Themes | `MThemesPage` | Preview cards (a mock of a page, a raised row and a filled button in the theme's own colours), 2 columns on a compact phone, more when wider; check badge on the current one; "Light mode" / "Dark mode" captions while following. Tapping calls `ThemeManager.choose`. Your own themes have a Delete button and long-press, both confirmed (and a TalkBack action). Import: `MobilePlatform.pickFile("theme", mime types)` opens the system picker (the backend copies the document into the app cache and answers with a local file, ADR-0318); where there is none (desktop preview) Qt's `FileDialog` stands in. The quick `MThemeSheet` from the account sheet stays. |
| History and stats | `MHistoryPage` | The desktop's `HistoryModel`, grouped by day (section headers), with this year's numbers from `LinerNotesModel` (minutes, top artist, longest streak) and a way into Liner Notes. Swipe a row to remove it: the row hides and the delete runs only when the snackbar goes without Undo (`showToast(text, "Undo", { run, dismissed })`); leaving the page commits it. Clear all is confirmed. Skeleton rows while loading; `MErrorState` with Retry on a read failure; an empty state otherwise. The one-time YouTube Music import row shows when signed in. |
| Liner Notes | `MLinerNotesPage` | The desktop's cards (`LinerNotesCard`, scaled to fit) in a snap pager with page dots, Previous / Next buttons (also TalkBack actions), the year switcher and Share (`ShareCardRenderer`). No AI paragraph; a `narrative` card is filtered out. The card is a fixed-format image (360 × 640 units), so its text doesn't follow the font scale; its accessible name carries the whole card. The groove animation stops when animations are off. In landscape the card keeps the full height on the left and the year, dots and buttons sit beside it. |
| About | `MAboutPage` | Version, engine API, the signing certificate's SHA-256 from `MobilePlatform.signingCertificateSha256` (grouped four pairs at a time, monospace; a placeholder note until a release key exists and off Android, ADR-0261), the daily update check (notify only) and Check now, on the phone "Share diagnostic bundle" with the crash report count (ADR-0323), the licence and the third-party list without the Windows-only entries. |
| Banners (14.6.8) | `MBanner` in `MShell` | Under the top app bar, pushing the page down: offline ("You're offline. Downloaded music still plays.", from `EngineBridge.online` through `MShell.offline`), the fallback player, and "Unrecorded x is available" with View and Dismiss. Height grows with the text; status role, not an alert. |
| Snackbars (14.6.8) | `MSnackbar`, `MShell` | `EngineBridge.toast` and `AppSettings.toast` now reach the snackbar too. The action label uses `Theme.inverseAccent` (ADR-0317), at least 4.5:1 on the plate in every theme and never grey. `show()` takes an optional `onDismissed`. |
| Error and retry (14.6.8) | `MErrorState` | The desktop's ErrorState on the phone: icon, message, detail, the offline hint, and a tonal Retry (48 dp). One alert node for TalkBack. Used by History and Liner Notes; the other 14.6 pages can use it the same way. |

Checked at 200 % font (no cut-off text, 48 dp targets) for the root, Data, Appearance, Account, Themes, About, History and the choice sheet; landscape uses the rail and the Themes grid widens.

## As built (14.2.6 system calls, 14.5.7 startup, 2027-01-01)

The phone shell now runs in the APK (ADR-0326): `MMain` is the window, the startup animation plays while the engine starts on a worker, and `MApp` loads once it is attached. ADR-0325 to ADR-0329.

| Area | Files | As built |
|---|---|---|
| Startup | `MainActivity.kt`, `app/android/ui/main.cpp`, `MMain` | System splash (`Theme.Unrecorded.Starting`, core-splashscreen, Android 11 too) held until Qt's first frame, then the in-app splash; window first, engine after (ADR-0210, ADR-0328) |
| First run | `MFirstRun`, `MApp` | Three steps, once (`mobile.first_run_done`): sign in or Not now; data choices (`network.mobile_quality`, `downloads.wifi_only`, `network.mobile_prefetch`); tips that follow the system (battery restriction, notifications) with buttons to the system pages. Skip from any step; Back goes one step, then leaves (ADR-0329) |
| System state | `AndroidUi.kt`, `MobilePlatformAndroid.cpp` | Insets and cutout, font scale, animator scale, TalkBack, dark mode, battery restriction, notification permission and the API 31+ palette, pushed on every change |
| Calls | same | Haptics, keep-screen-on (full-screen lyrics while playing), obscured-touch filter (confirm sheets), share text or a PNG (FileProvider), the document picker (a copy in `cache/picked/`), system settings pages, the notification permission, the signing certificate, predictive back on API 34+ (ADR-0327) |

Checked on the API 30 and API 37 emulators with `tools/android/ui-check.ps1` (TESTING.md, PLATFORM_ANDROID.md); the first run in `tst_mobile_firstrun.qml`.

## Later (not M14)

- Home-screen widgets: a 4×1 mini player and a 2×2 artwork-plus-controls widget, through `RemoteViews` or Glance in Kotlin, reading the session.
- Android Auto (ADR-0254).
- Tabletop posture.
- In-app QR scanning.
- Smart downloads.
- Visualizer as an opt-in.
- Settings and themes backup opt-in.
- Material You themed icon variants beyond the monochrome layer.

## Sources

Read on 2026-12-29. Material 3 values (navigation bar, sheets, motion, type, shape) are from the M3 spec pages; M3 Expressive values are noted where they differ.

- Material 3: [navigation bar](https://m3.material.io/components/navigation-bar/specs), [navigation rail](https://m3.material.io/components/navigation-rail/specs), [bottom sheets](https://m3.material.io/components/bottom-sheets/specs), [easing and duration tokens](https://m3.material.io/styles/motion/easing-and-duration/tokens-specs), [type scale tokens](https://m3.material.io/styles/typography/type-scale-tokens), [shape corner radius scale](https://m3.material.io/styles/shape/corner-radius-scale), [M3 Expressive (motion springs)](https://developer.android.com/develop/ui/compose/designsystems/material3-expressive)
- Android: [predictive back](https://developer.android.com/design/ui/mobile/guides/patterns/predictive-back), [edge-to-edge](https://developer.android.com/develop/ui/views/layout/edge-to-edge), [touch target size](https://support.google.com/accessibility/android/answer/7101858), [dynamic colours](https://developer.android.com/develop/ui/views/theming/dynamic-colors), [media controls](https://developer.android.com/media/implement/surfaces/mobile), [notification permission](https://developer.android.com/develop/ui/compose/notifications/notification-permission), [window size classes](https://developer.android.com/develop/ui/compose/layouts/adaptive/use-window-size-classes), [Android 16 orientation changes](https://developer.android.com/about/versions/16/behavior-changes-16#ignore-orientation), [haptics principles](https://developer.android.com/develop/ui/views/haptics/haptics-principles), [accessibility principles](https://developer.android.com/guide/topics/ui/accessibility/principles), [AccessibilityAction](https://developer.android.com/reference/android/view/accessibility/AccessibilityNodeInfo.AccessibilityAction), [Android 14 (non-linear font scaling)](https://developer.android.com/about/versions/14), [Data Saver](https://developer.android.com/develop/connectivity/network-ops/data-saver), [Doze and App Standby](https://developer.android.com/training/monitoring-device-state/doze-standby)
- Qt 6.12: [what's new](https://doc.qt.io/qt-6/whatsnew612.html), [SafeArea](https://doc.qt.io/qt-6/qml-qtquick-safearea.html), [Android platform notes](https://doc.qt.io/qt-6/android-platform-notes.html)
- Apps: [YouTube Music audio quality](https://support.google.com/youtubemusic/answer/9076559), [YouTube Music mobile streaming quality](https://support.google.com/youtubemusic/answer/6313535), [Spotify audio quality](https://support.spotify.com/us/article/audio-quality/), [Spotify data use](https://support.spotify.com/us/article/internet-and-data-usage/), [Spotify offline](https://support.spotify.com/us/article/listen-offline/), [Spotify Jam](https://support.spotify.com/us/article/jam/), [Spotify lyrics](https://support.spotify.com/us/article/lyrics/), [Apple Music lyrics](https://support.apple.com/HT204459), 9to5Google on [YouTube Music's mini player](https://9to5google.com/2023/05/10/youtube-music-miniplayer-redesign/), [swipe gesture](https://9to5google.com/2024/06/08/youtube-music-swipe-gesture), [dismiss queue](https://9to5google.com/2023/07/13/youtube-music-dismiss-queue/), sleep timers in [YouTube Music](https://9to5google.com/2023/04/27/youtube-music-sleep-timer-rolling-out/), [Spotify](https://9to5google.com/2019/05/27/spotify-sleep-timer-android/) and [Apple Music](https://9to5google.com/2022/05/03/apple-music-sleep-timer/)
