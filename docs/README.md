# Unrecorded documentation

A map of every document in `docs/`, grouped by who it's for. If you just want to use the app, read the [user guide](USER_GUIDE.md).

```mermaid
flowchart LR
    U["Using the app"] --> UG["USER_GUIDE"]
    C["Contributing"] --> AR["ARCHITECTURE · CONVENTIONS<br/>BUILD · TESTING · ROADMAP"]
    AR --> EN["Engine<br/>engine/*"]
    AR --> UI["Qt UI<br/>ui/*"]
    AR --> JC["Jam and Connect<br/>jam/*"]
    AR --> AI["AI and MCP<br/>ai/*"]
    EN & UI & JC & AI --> SO["Security and operations<br/>SECURITY · DEPENDENCIES · JAM_OPERATIONS"]
```

## For users

| Document | What it covers |
|---|---|
| [USER_GUIDE.md](USER_GUIDE.md) | Installing, signing in, playing, the Jam, Connect, Spotify migration, AI features, privacy, troubleshooting and uninstalling |
| [releases/v1.0.0.md](releases/v1.0.0.md) | Release notes for 1.0.0 |
| [../DISCLAIMER.md](../DISCLAIMER.md) | What Unrecorded is and isn't (not affiliated with Google or YouTube) |
| [../LICENSE](../LICENSE) | PolyForm Noncommercial 1.0.0 |

## For contributors: start here

| Document | What it covers |
|---|---|
| [../CONTRIBUTING.md](../CONTRIBUTING.md) | How to contribute |
| [ARCHITECTURE.md](ARCHITECTURE.md) | The layers (engine, UI, Jam server), the main seams, the on-disk layout and the diagram conventions every doc follows |
| [CONVENTIONS.md](CONVENTIONS.md) | C++ and QML style, threading rules, commit messages |
| [BUILD.md](BUILD.md) | Toolchain, presets, where the builds go, packaging and release |
| [TESTING.md](TESTING.md) | Unit, QML and live tests, fixtures, the isolated test home |
| [ROADMAP.md](ROADMAP.md) | The plan, phase by phase, with what's done |
| [DECISIONS.md](DECISIONS.md) | Architecture decision records (ADRs): why things are the way they are |
| [ENGINE_API.md](ENGINE_API.md) | The engine-to-UI contract: commands, events, snapshots and their versions |
| [PERFORMANCE.md](PERFORMANCE.md) | Budgets and measurements: startup, memory, playback |
| [TROUBLESHOOTING.md](TROUBLESHOOTING.md) | Triage when YouTube changes something, and the incident log |

## Engine

| Document | What it covers |
|---|---|
| [engine/AUTH.md](engine/AUTH.md) | Sign-in, the encrypted session, request signing, accounts and brand accounts, default and removed accounts, sign-out |
| [engine/INNERTUBE.md](engine/INNERTUBE.md) | YouTube Music's internal API: requests, parsers, fixtures, parser drift |
| [engine/STREAM_RESOLVER.md](engine/STREAM_RESOLVER.md) | Turning a song into a playable stream: cipher, PoToken, format choice, the JS sandbox |
| [engine/AUDIO_PIPELINE.md](engine/AUDIO_PIPELINE.md) | Fetching, decoding, output devices, gapless, crossfade, loudness |
| [engine/FALLBACK_PLAYER.md](engine/FALLBACK_PLAYER.md) | YouTube's own player as a backup: when it takes over and how it's locked down |
| [engine/LIBRARY_AND_SEARCH.md](engine/LIBRARY_AND_SEARCH.md) | Library sync and the instant local search |
| [engine/QUEUE_AND_RADIO.md](engine/QUEUE_AND_RADIO.md) | Queue, shuffle, repeat, radio, and the last song after a restart |
| [engine/CACHE_AND_ENCRYPTION.md](engine/CACHE_AND_ENCRYPTION.md) | Encrypted audio cache, downloads, page cache, offline mode |
| [engine/LYRICS.md](engine/LYRICS.md) | Lyrics sources, sync, the lyrics view and share cards |
| [engine/MIGRATION.md](engine/MIGRATION.md) | Spotify migration, the matcher, and two-way sync with its guards |
| [engine/LOGGING.md](engine/LOGGING.md) | Log categories, levels and redaction |

## UI

| Document | What it covers |
|---|---|
| [ui/QT_UI.md](ui/QT_UI.md) | The Qt Quick app: bridges, models, routing, every page, the player, accessibility, motion |
| [ui/THEMING_AND_SKINS.md](ui/THEMING_AND_SKINS.md) | Themes, the colour editor, `.ytmtheme` files, skins and their safety rules |
| [ui/MOBILE_UX.md](ui/MOBILE_UX.md) | The Android client's screens: navigation, mini player, sheets, gestures, dp/sp specs, motion, accessibility, tablets and foldables, data and battery budgets |
| [examples/skins/](examples/skins/compact-sidebar/skin.json) | An example skin (`compact-sidebar`) |
| [ui/WEB_UI_BRANCH.md](ui/WEB_UI_BRANCH.md) | The alternative web UI on the `ui/web` branch and its bridge |
| [PLATFORM_WINDOWS.md](PLATFORM_WINDOWS.md) | Media keys, tray, taskbar, links, crash reports, the installer and the update check |
| [PLATFORM_ANDROID.md](PLATFORM_ANDROID.md) | The Android client's processes, manifest, media session, login WebView, Keystore, JS sandbox service, links and packaging |
| [ANDROID_PORTABILITY.md](ANDROID_PORTABILITY.md) | What each module needs for Android, the effort, and what's dropped or deferred |

## Jam and Connect

| Document | What it covers |
|---|---|
| [jam/JAM_PROTOCOL.md](jam/JAM_PROTOCOL.md) | The wire protocol: envelope, events, commands, server identity proof |
| [jam/JAM_SERVER.md](jam/JAM_SERVER.md) | The server (`server/jam`): rooms, gateway, limits, scale-out |
| [jam/JAM_CLIENT_SYNC.md](jam/JAM_CLIENT_SYNC.md) | How the app stays in step: clock sync, drift correction, track changes |
| [jam/CONNECT.md](jam/CONNECT.md) | Connect: pairing, sealed messages, moving playback, the phone remote |
| [jam/JAM_OPERATIONS.md](jam/JAM_OPERATIONS.md) | Running a server: your own (VPS, Fly.io, home) or the production ones, keys, monitoring |

## AI

| Document | What it covers |
|---|---|
| [ai/AI_AND_MCP.md](ai/AI_AND_MCP.md) | Listening history, the MCP server and its consent gate, the built-in assistant, Liner Notes. Its rules are mandatory |

## Security and operations

| Document | What it covers |
|---|---|
| [SECURITY.md](SECURITY.md) | Threat model and every security finding, by milestone, with its fix and test |
| [security/findings.json](security/findings.json) | The findings in machine-readable form |
| [DEPENDENCIES.md](DEPENDENCIES.md) | Every dependency: pinned version, provenance, CVE checks |
| [dependencies.lock.json](dependencies.lock.json) | The pinned versions the automated CVE check sends to OSV.dev |
| [cve-allowlist.json](cve-allowlist.json) | Advisories reviewed and judged not to apply, with reasons |

## Diagrams

Animated diagrams live in [diagrams/](diagrams/). They're plain SVG with SMIL animation (no scripts), so they play on GitHub and in any browser. User-facing ones: [jam-join.svg](diagrams/jam-join.svg), [connect-move-playback.svg](diagrams/connect-move-playback.svg), [migration-move.svg](diagrams/migration-move.svg). The rest illustrate the engine and are linked from the docs above.
