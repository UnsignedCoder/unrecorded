# Theming and skins

> **When to read this:** touching theme tokens, `.ytmtheme` import, the theme editor, skin folders, the skin API or hot reload.

**Status:** Built (Phase 6, 2026-11-26). The sections down to "Open questions" are the original plan; "Themes as built", "Skins as built" and "M6 hardening" describe the code.

> **Brand colours are not theme tokens.** The Unrecorded mark (`app/resources/brand/`, ADR-0084) keeps its teal-to-violet gradient in every theme, like share cards do, because it identifies the app; the startup overlay's background does follow `Theme.background`.

## Two tiers of customisation

```mermaid
flowchart TD
    subgraph T1["Tier 1: theme tokens, data only"]
        BI["built-ins<br/>Default Dark, AMOLED,<br/>Nord, Catppuccin Mocha,<br/>Daylight (light)"]
        IMP[".ytmtheme import"] --> AL{"allowlisted<br/>tokens only?"}
        AL -- no --> REJ["drop unknown keys"]
        AL -- yes --> TM
        BI --> TM["ThemeManager"]
        ED["theme editor<br/>live preview"] --> TM
        TM --> TS["Theme singleton"]
    end
    subgraph T2["Tier 2: QML skins, code"]
        SF["%APPDATA%\Unrecorded\skins\name\<br/>skin.json + QML"] --> SCAN{"InspectFolder:<br/>no DLL/EXE, no plugin qmldir,<br/>no links, ≤256 files / 16 MB"}
        SCAN -- fails --> BAD["invalid, never loads"]
        SCAN -- "ok + SHA-256" --> WARN{"consent stored for<br/>this exact digest?"}
        WARN -- no --> ASK["'skins are code' prompt"] --> SM
        WARN -- yes --> SM["SkinManager<br/>per-component override"]
        SM --> NAM["OfflineQmlNetworkFactory<br/>blocks all network"]
        SM --> URLI["SafeUrlInterceptor<br/>active skin folder only"]
        SM --> EXT["ExternalUrlGuard<br/>openUrlExternally allowlist"]
    end
    TS --> UI["QML UI"]
    SM --> UI
```

## Hot reload

```mermaid
sequenceDiagram
    autonumber
    participant FS as Skin file
    participant W as QFileSystemWatcher
    participant SM as SkinManager
    participant E as QQmlEngine
    FS->>W: file changed
    W->>SM: notify
    SM->>E: clearComponentCache
    SM->>E: reload affected components
    E-->>SM: loaded, or error shown and default kept
```

## Design decisions

- **Theme tokens** cover colours, typography, spacing, radii and motion durations. The doc's `.ytmtheme` format is imported with **allowlisted tokens only** (doc §5.3 security rule). Anything outside the allowlist is ignored.
- **Skins are code**, so using one shows a warning, and the consent covers **that exact content** (SHA-256 of the folder). Skin QML has **no network access** (`QQmlNetworkAccessManagerFactory` blocks it), **no native code**, and can open only allowlisted https pages externally (M6, below).
- Skins live in `%APPDATA%\Unrecorded\skins\<name>\` with a `skin.json` manifest and QML files that override the default skin component by component.
- A documented **skin API** lists which bridge objects and components are exposed.
- Built-in themes ship as `app/resources/themes/*.json`.

## Token allowlist

| Group | Tokens (validation) |
|---|---|
| Colours | `background`, `surface`, `surfaceRaised`, `overlay`, `textPrimary`, `textSecondary`, `textDisabled`, `accent`, `accentText`, `divider`, `hover`, `pressed`, `focus`, `danger`, `success`; **layered surfaces (ADR-0151):** `acrylic`, `acrylicRaised`, `hairline`, `shadow`; **the visualizer's base tint (ADR-0161):** `visualizerAcrylic`; **tooltips:** `tooltip` (dark acrylic, default `#eb0b0b0d`; a contrast theme makes it the system button face; menus and the Jam and Devices panels lay it over the opaque `background`, so they are solid whatever its alpha, ADR-0232); **the snackbar action (ADR-0317):** `inverseAccent` (the accent for the inverse plate, which is `textPrimary`; read through `Theme.inverseAccent`, which nudges it to 4.5:1 if a theme gets it wrong) (all `#RGB`, `#RRGGBB` or `#AARRGGBB`) |
| Typography | `fontFamily` (plain name), `font.caption` 9–24, `font.body` 10–28, `font.title` 12–40, `font.headline` 16–64, `font.display` 20–96 |
| Spacing | `spacing.xs` 0–16, `s` 0–24, `m` 0–32, `l` 0–48, `xl` 0–64, `xxl` 0–96 |
| Radii | `radius.s` 0–32, `m` 0–48, `l` 0–64, `pill` 0–999 |
| Motion (ms, ADR-0150) | `motion.fast` 0–1000, `normal` 0–2000, `slow` 0–4000, `page` 0–1000, `panel` 0–1000, `list` 0–1000, `shimmer` 0–6000, `spinner` 0–4000, `ambient` 0–120000, `splash` 0–3000 |
| Material (ADR-0151) | `material.blur` 0–64 (px, backdrops only), `material.saturation` 0–1, `material.elevation` 0–32 (shadow px) |
| Visualizer (ADR-0161) | `visualizer.opacity` 0–1, `visualizer.resolution` 0.1–1 (fraction of the window the layer renders at) |

### Motion and surface tokens (2026-11-27, ADR-0150, ADR-0151)

```mermaid
flowchart LR
    J["theme JSON: motion.*"] --> V{"in range?"}
    V -- no --> K["keep previous value, report"]
    V -- yes --> T["Theme.Motion (export keeps these)"]
    T --> X["× user speed (0.6 / 1 / 1.5)"]
    X --> Z{"animation off<br/>(user or Windows)?"}
    Z -- yes --> O["Theme.motion.* = 0"]
    Z -- no --> M["Theme.motion.* (whole ms)"]
```

- **Motion** tokens are the theme's base durations; what QML reads (`Theme.motion.x`) is that value times the user's speed setting, or 0 when the user's Animations switch or Windows "Animation effects" is off. Exports (`ToJson`) keep the theme's own numbers. `Theme.motionScale` and `Theme.animationsEnabled` are read-only for QML and skins; the setting itself is `AppSettings` `ui.motion.speed` / `ui.motion.enabled`.
- **Layered surfaces:** `acrylic` is the translucent layer over a moving backdrop (visualizer, art); `acrylicRaised` the floating material (menus, toasts, tooltips, dialogs, the drag ghost); `hairline` the 1 px edge that replaces borders; `shadow` the drop shadow of elevated surfaces. Under a Windows contrast theme they become the window colour, the button face, the window text colour and transparent.
- **Built-in defaults** (every built-in theme defines all of them; `Theme::Reset` holds Default Dark's):

| Theme | `acrylic` | `acrylicRaised` | `hairline` | `shadow` |
|---|---|---|---|---|
| Default Dark | `#c70e0e10` | `#eb212126` | `#1affffff` | `#73000000` |
| AMOLED | `#d1000000` | `#f0161616` | `#1fffffff` | `#99000000` |
| Nord | `#c72e3440` | `#eb434c5e` | `#1feceff4` | `#59000000` |
| Catppuccin Mocha | `#c71e1e2e` | `#eb313244` | `#1fcdd6f4` | `#66000000` |

  Motion defaults are the same in all four (fast 120, normal 200, slow 320, page 220, panel 260, list 180, shimmer 1300, spinner 900, ambient 48000, splash 1200) and `material` is blur 48, saturation 0.35, elevation 8.
- **Skins** get the new `Surface` component (`import YtmDesktop`: raised material, hairline, `elevated` shadow) and `DragReorder` (drag-to-reorder state for a vertical list). A skin `Sidebar` keeps working: the shell reads its `implicitWidth`, so a skin may animate its own width or not; the compact setting is `AppSettings.value("ui.sidebar.compact")`.

## Skin API

| Exposed object / component | Purpose |
|---|---|
| | |

## Tasks (from the plan)

- [ ] 6.4.1 `Theme` singleton from theme JSON
- [ ] 6.6.1 Built-in themes
- [ ] 6.6.2 `.ytmtheme` import with allowlist
- [ ] 6.6.3 In-app theme editor with live preview
- [ ] 6.7.1 Skin folders and `skin.json` manifest
- [ ] 6.7.2 Documented skin API
- [ ] 6.7.3 Hot reload
- [ ] 6.7.4 Skin security: install warning, network blocked

**Exit M6:** themes switch live and editing a skin QML file hot-reloads.

## Open questions / to fill in during implementation

- Value validation per token (colour formats, numeric ranges).
- `skin.json` manifest schema and versioning against the skin API.
- ~~Can a skin import arbitrary QML modules?~~ Only what's on the hardened import path (`qrc:` and the app folder: our module and the deployed Qt modules) plus files inside its own folder. M6, below.
- ~~What else a skin could reach (`Qt.openUrlExternally`, native plugins)?~~ Answered in "M6 hardening" below.

## Themes as built (6.6, 2026-11-26)

```mermaid
flowchart LR
    F[".ytmtheme (untrusted)"] -->|"≤64 KB, JSON object, local file only"| V["standalone Theme.Load<br/>allowlist: hex colours, ranged numbers,<br/>plain font name; rest reported"]
    V -->|"re-serialised validated tokens only"| D["themes/&lt;slug&gt;.ytmtheme"]
    D --> M["ThemeManager.apply(id)"]
    B["built-ins (qrc): Default Dark · AMOLED · Nord · Catppuccin Mocha"] --> M
    M --> T["Theme (the one QML singleton)"]
    M --> S["settings.json ui.theme"]
    E["Appearance page: live colour editor"] -->|setColor| T
```

- **ThemeManager** (C++ QML singleton): `themes`, `currentId`, `problems`; `apply`, `importTheme`, `setColor`, `saveAs`, `remove`, `exportCurrent`, `colorTokens`, `colorOf`. The saved theme is restored before QML loads, so the first frame already has the right colours.
- **Import security:** only local files of 64 KB or less that parse as a JSON object. The theme is validated by a standalone `Theme`, and **only the re-serialised allowlisted tokens are written to disk**: unknown keys, `url(...)`, scripts and font paths never survive (tested with a malicious file). File names come from a slug of the theme name (`../../Windows/System32/evil` → `windows-system32-evil.ytmtheme`). User theme ids must equal their slug, so no id can reach outside the folder. Built-ins can't be deleted.
- **Bug found live:** `Theme` had a public default constructor, so QML built its own instance and never called `create()`. ThemeManager changed a Theme nobody drew with: the page said "Nord, in use" while the window stayed Default Dark. The constructor is now private (QML must use `create()`), with `Theme::MakeStandalone()` for tests and validation.
- **Verified live:** started with `ui.theme = builtin:nord` (restored), opened Appearance, clicked Catppuccin Mocha: the background pixel became #1e1e2e and settings.json was updated. Built-in palettes: Nord (Arctic Ice Studio, MIT) and Catppuccin (MIT) are credited in their files.

## Skins as built (6.7, 2026-11-26)

```mermaid
sequenceDiagram
    participant U as User
    participant SM as SkinManager
    participant Q as QML (Loader slots)
    U->>SM: Use "compact-sidebar"
    SM->>SM: validate skin.json (≤16 KB, allowlisted overrides, files present)
    SM-->>U: consentNeeded (first time): "skins are code"
    U->>SM: trust() (remembered: ui.skins.consent digest)
    SM->>Q: revision++ → Loader source = file:///…/Sidebar.qml?rev=N
    Note over Q: QML network = OfflineQmlNetworkFactory (all refused)
    U->>SM: edits Sidebar.qml
    SM->>SM: watcher → 150 ms debounce → clearComponentCache, revision++
    SM->>Q: slot re-created with the new file
```

### Skin API (6.7.2)
A skin is a folder in `%APPDATA%/…/skins/<id>/` (`id`: lower-case letters, digits, `-`, `_`):
- `skin.json`: `{"name", "version", "author", "overrides": ["PlayerBar", "Sidebar"]}`
- one `<Component>.qml` per override, at the top of the folder.

**Overridable components:** `PlayerBar`, `Sidebar`, `LyricsView`, `ShareCard` (Phase 8) and `VisualizerBackground` (UI polish 2026-11-27; it receives `running`, and in Now Playing `paletteSource`, after load, and should keep `style`, `intensity`, `playing` and `acrylic`; it gets `AudioVisualizer` and the four built-in shaders, never its own). Sidebar replacements receive `property var router` after load (Router: `current`, `go(page, props)`, `back()`, `forward()`). A `LyricsView` receives `lyrics` (a `LyricsModel`), `fullScreen` and `paletteSource` (a `PaletteExtractor`) after load and should emit `fullScreenToggled()`; a `ShareCard` must keep ShareCard.qml's properties (`lines`, `pages`, `page`, `template`, `aspect`, `tall`, `fontPx`, ...) because the share editor binds them and `ShareCardRenderer` steps `page` when saving. Skins also get `LyricsBackdrop`, `LyricsLine`, `GapDots` and `LyricsModel` from `import YtmDesktop`.

**What a skin may use:** `import YtmDesktop` gives every design component (Button, IconButton, Slider, Card, TrackRow, Artwork, Icon, Label, …), `Theme` (tokens), `EngineBridge`, `PlayerBridge`, `ThemeManager` and the models (`ShelfPageModel`, `TrackListModel`, `QueueListModel`, `LibraryModel`). The example is `docs/examples/skins/compact-sidebar/` (icon-only sidebar).

### Security (6.7.4)
- **Skins are code.** No skin runs until the user accepts a warning for that skin. The warning spells out what a skin could do: change what you see, or act as you (play, like, edit playlists).
- **No network from QML at all:** `OfflineQmlNetworkFactory` refuses every request except `qrc:`/`data:` (XHR, remote `source:`, remote imports). Tested for https, http, ftp and file, and live: the example skin's XHR to example.com reports "network blocked".
- **No file APIs:** QML has none, and Qt's file XHR is off. Only allowlisted component names are loaded, from the skin's own folder.
- **Remaining risk (documented):** a trusted skin can call bridge commands the user could (such as `EngineBridge.signOut`, `rateTrack`) and `Qt.openUrlExternally`. That's why trust is explicit and per skin.

### Hot reload (6.7.3)
**M6 change:** live reload of *changed content* is now a skin **developer mode** feature (settings `ui.skins.devMode: true`, edited by hand; QML can read it but not set it). Without it, any change to the active skin's files stops the skin and asks for consent again (see "M6 hardening").

A watcher on every folder and file of the active skin coalesces a burst of change notifications into one reload (150 ms debounce: one save = one reload, tested), clears the QML component cache and bumps `revision`. The shell's Loaders read `SkinManager.revision` in their `source` binding. A bare `componentUrl()` call wouldn't re-run: this was found live, when the first hot reload toasted but didn't redraw. Verified by pixel: the sidebar changed from (23,23,26) to the edited #3a1d4a without a restart. If a skin becomes invalid, the app falls back to the built-in look.

## M6 hardening (security pass, 2026-11-26)

```mermaid
stateDiagram-v2
    [*] --> Scanned: activate(id)
    Scanned --> Invalid: native code / plugin qmldir / link / too big
    Scanned --> Prompt: digest ≠ consented digest
    Prompt --> Scanned: trust(id) but folder changed meanwhile
    Prompt --> Active: trust(id), digest unchanged → consent[id] = digest
    Scanned --> Active: digest = consented digest
    Active --> Active: file changed, dev mode → consent follows, reload
    Active --> Prompt: file changed, no dev mode → built-in look
    Active --> [*]: deactivate()
```

**No native code (research: QML `qmldir` `plugin` lines are a LoadLibrary primitive; plugin systems like VS Code extensions, OBS/Winamp plugins and Discord's modules have all been used to sideload DLLs).**
- `SkinManager::InspectFolder` walks the whole skin folder (hidden and system files too) and refuses: `.dll .exe .so .dylib .pyd .node .ocx .cpl .scr .sys .drv .com .msi .msix .appx .bat .cmd .ps1 .vbs .wsf .hta .lnk .url .jar .bundle`; any file whose bytes start with a PE (`MZ`), ELF or Mach-O header, whatever its name; symlinks, junctions and shortcuts; any `qmldir` (any case, any depth) with `plugin`, `optional plugin`, `classname`, `linktarget` or `prefer`; more than 256 files or 16 MB. One problem makes the whole skin invalid; consent can't override it.
- `SafeUrlInterceptor` lets QML load files under the skins folder **only from the active skin's folder**, so a trusted skin can't `import "../other-skin"` (an unvetted folder). A skin `qmldir` is re-checked when the type loader actually opens it, which closes a swap between the scan and the load. NTFS alternate data streams (`Sidebar.qml:payload`) are refused: their bytes aren't in the digest.
- `SkinManager::HardenEngine` reduces the engine's import paths to `qrc:` and the app folder (dropping `QML_IMPORT_PATH`, `QML2_IMPORT_PATH` and anything else) and sets the plugin path list to `"."` (next to the module's own `qmldir`, where windeployqt puts Qt's QML plugins): no `QML_PLUGIN_PATH`, no Qt build prefix. Measured defaults on our relocatable Qt: imports `<app>`, `qrc:/qt-project.org/imports`, `qrc:/qt/qml`, `<app>/qml`; plugins `<app>/plugins`, `.`. The QML test runner uses the same hardening, so the whole UI is tested with it.

**Consent bound to content.** Consent is stored as `ui.skins.consent: {id: sha256}` over the sorted `(relative path, size, bytes)` of every file in the skin folder. On activation, restore and reload, the digest is recomputed; a different digest is "not consented" (the Themes page shows the skin as changed). `trust()` checks the digest the prompt was shown for: a skin changed while the dialog was open is prompted again. Pre-M6 name-only trust (`ui.skins.trusted`) is ignored and cleared.
- **Hot reload decision:** without developer mode, a change to the active skin goes back to the built-in look and re-prompts (the new code never runs). With `ui.skins.devMode` the consent follows the edits, because the person editing is the author. Developer mode is settings-only: QML (and so a skin) can't turn it on. ADR-0025.
- **What the digest does and doesn't stop:** it stops content swapped by something other than the user after consent (a synced or shared folder, a skin pack "updater", a downloaded archive re-extracted over the folder). Malware already running as the user can rewrite settings.json too; that's outside what a consent dialog can defend.

**`Qt.openUrlExternally` is gated (research: Follina `ms-msdt:` CVE-2022-30190, `search-ms:` remote search lures, `ms-officecmd:` argument injection, `ms-appinstaller:` abuse, `file://host/share` NTLM leaks).** `ExternalUrlGuard` is installed as the `QDesktopServices` handler for every guarded scheme: a fixed list of common and abused schemes, `""` and all single letters (`C:/x.exe` parses as scheme `c`), and every URL protocol registered in HKCR at startup (368 on the dev machine, ~100 ms). Only `https` to `music.youtube.com`, `www.youtube.com`, `youtube.com` and `github.com/UnsignedCoder/unrecorded…` pass, plus the skins folder itself ("Open skins folder"). Everything else is logged at Warning (scheme only) and dropped.

**Remaining risk (documented):** a trusted skin still runs with the user's in-app powers (bridge commands such as `EngineBridge.signOut`, `rateTrack`) and can call `SkinManager.trust`/`activate` itself; it can't add files to its own folder (no file APIs), so it can't extend itself. A URL protocol registered by another program after the app started isn't guarded until the next start.

## Visualizer tokens (UI polish 2026-11-27, ADR-0161)

```mermaid
flowchart LR
    T["theme JSON"] -->|"colors.visualizerAcrylic (hex, allowlisted)"| A["acrylic tint over the visualizer<br/>and the cover backdrop"]
    T -->|"visualizer.opacity 0..1"| O["layer opacity"]
    T -->|"visualizer.resolution 0.1..1"| R["layer render size<br/>(lower = softer, cheaper)"]
```

| Token | Default Dark | AMOLED | Nord | Catppuccin Mocha | Range |
|---|---|---|---|---|---|
| `colors.visualizerAcrylic` | `#b3070709` | `#c7000000` | `#a6242933` | `#b311111b` | any `#RGB`/`#RRGGBB`/`#AARRGGBB` |
| `visualizer.opacity` | 1 | 1 | 1 | 1 | 0..1 |
| `visualizer.resolution` | 0.25 | 0.25 | 0.25 | 0.25 | 0.1..1 |

Same validation as every token: unknown keys are reported and ignored, out-of-range numbers are refused. A theme can make the visualizer subtler or crisper; it can't load a shader.

**Next to the surface tokens (ADR-0151).** `visualizerAcrylic` is the one base tint drawn over the moving backdrop itself (the window's visualizer, or Now Playing's cover), under every page. `acrylic` and `acrylicRaised` tint surfaces layered on top of that base, so they stay separate tokens with their own alpha. The cover backdrop's blur is a backdrop blur, drawn once per artwork, so it reads `material.blur` and `material.saturation`. The visualizer layer itself takes no blur: its softness is the low-resolution upscale (`visualizer.resolution`). Its animations read `Theme.motion` like everything else.


## Phone form factor and System colours (14.5.1, ADR-0280, ADR-0282)

- `Theme.formFactor` is `Desktop` or `Mobile`. On Mobile, `Theme.motion` reads the theme's optional `mobile.motion` object (same keys as `motion`: `fast`, `normal`, `slow`, `page`, `panel`, `list`, all in ms and validated like the desktop ones). When the object is missing, the mobile defaults 100/250/400/300/350/200 apply. Durations are multiplied by the system animator scale (`MobilePlatform.animatorScale`); a scale of 0 turns animations off, like the reduced-motion setting. `Theme.fontFamily` is empty on Mobile, so the system font is used.
- Phone sizes are not theme tokens. They live in `app/qml/mobile/MTokens.qml`: touch target 48, row heights 56/64/72, mini player 64, navigation bar 80, top app bar 64, the sp type scale, spacing, radii and the size-class breakpoints (600 and 840 dp).
- **System colours** (`builtin:system`) is built at run time from Android's tonal palettes by `DynamicColourTheme::Build`. Each role takes the first tone that passes its contrast floor: text and secondary text at least 4.5:1 on the surfaces, accent at least 4.5:1 on the background, accentText at least 4.5:1 on the accent. If no tone passes, the theme isn't offered. It appears second in the theme list only while the platform offers a palette (API 31+), never on Android 11. If the palette goes away while the theme is in use, the default theme returns. It follows the system's dark mode. Daylight (below) is the light built-in for Android 11 and the desktop.
- `Theme::ToJson` (export) writes the `mobile` section too, so an exported theme keeps its phone motion.

## Daylight, follow the system, and the snackbar action (14.6.6, ADR-0315, ADR-0316, ADR-0317)
- **Daylight** (`builtin:daylight`, `app/resources/themes/daylight.json`) is the light built-in, for both form factors. Near-white page (`#fafafa`), zinc text (`#18181b`, secondary `#55555e`), a deeper crimson accent (`#c41e3a`, white label 5.8:1, 5.6:1 on the page), focus blue `#2456d6`. Its acrylic layers are light and translucent; its overlay and shadow stay dark. Listed last among the built-ins, so the existing order and ids don't move.
- **Contrast checks every built-in passes** (`EveryBuiltInThemeKeepsAccentLabelsAtWcagAa`, `EveryBuiltInThemeKeepsTextAndSnackbarActionAtWcagAa`): accentText on accent, accent on background, textPrimary and textSecondary on the background and on surfaceRaised, the snackbar label (background on textPrimary) and `inverseAccent` on textPrimary, all at least 4.5:1; `inverseAccent` must keep a hue (HSL saturation above 0.2), so the action never turns grey. Daylight's values: textSecondary on surfaceRaised 6.0:1, danger on surfaceRaised 5.4:1, inverseAccent `#ff8a9b` on the `#18181b` plate 7.9:1.
- **`inverseAccent`** per built-in: Default Dark `#c2183a`, AMOLED `#c8102e`, Nord `#2f6a88` (Frost, darkened: 5.2:1 on Snow Storm `#eceff4`; Nord's own `#88c0d0` is 1.6:1 there, which is why the action used to fall back to grey), Catppuccin Mocha `#7028cc`, Daylight `#ff8a9b`. `Theme.inverseAccent` reads the token and, if it is under 4.5:1 on the plate (an old or careless user theme), walks its HSL lightness away from the plate until it passes, keeping the hue. A Windows contrast theme maps it to the window colour, like the label.
- **Follow the system** (`ThemeManager.followSystem`, settings `ui.theme_follow_system`, `ui.theme_light`, `ui.theme_dark`): two slots. Choosing a theme through `ThemeManager.choose(id)` while following puts it in the slot of its own brightness (`isDark(id)`, by the background's contrast with white and black); System colours takes the slot of the mode in use. The light slot defaults to System colours when the phone offers them (Android 12+), else Daylight; the dark slot defaults to Default Dark. A slot naming a deleted theme falls back to its default. Turning following on keeps the theme in use: it becomes its slot. The phone's mode comes from `MobilePlatform.darkMode` (the platform backend); the desktop's from Qt's `QStyleHints::colorScheme` (Windows' app mode), with "unknown" counted as dark. `apply(id)` stays the plain apply for the editor and imports.
