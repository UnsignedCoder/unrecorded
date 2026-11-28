<p align="center"><img src="app/resources/brand/unrecorded-app.svg" width="104" alt="Unrecorded logo"></p>

<h1 align="center">Unrecorded</h1>

<p align="center">
  <b>A native, lightweight YouTube Music desktop client for Windows.</b><br>
  No Electron. No browser in the playback path. A purpose-built C++ engine and a Qt Quick interface.
</p>

<p align="center">
  <a href="https://github.com/UnsignedCoder/unrecorded/releases/latest">Download</a> ·
  <a href="docs/USER_GUIDE.md">User guide</a> ·
  <a href="docs/README.md">Documentation</a> ·
  <a href="docs/ROADMAP.md">Roadmap</a> ·
  <a href="docs/SECURITY.md">Security</a>
</p>

---

## Why

Most desktop YouTube Music apps wrap the website in a browser. Unrecorded doesn't: its engine talks to YouTube Music's own API with your Premium session, resolves and decodes the audio itself, and plays it straight to your sound card. The result starts in half a second, idles at a fraction of a percent of CPU, and does things a web wrapper can't.

<p align="center"><img src="docs/diagrams/architecture-flow.svg" width="760" alt="Animated diagram: the Qt UI talks to the engine, which reaches YouTube Music, decodes and plays audio"></p>

## Features

| | |
|---|---|
| **Native playback** | Up to 256 kbps with Premium, gapless, crossfade (0 to 12 s), loudness normalisation, output device switching. If YouTube changes something and native playback breaks, it falls back to YouTube's own player so the music keeps going. |
| **Your library, instantly** | Library, Home, Explore, charts, moods, albums, artists and playlists, cached on your PC: pages open at once and refresh quietly. Search 50,000 tracks in a third of a millisecond, even offline. |
| **Synced lyrics** | Line-by-line highlighting (word by word where the lyrics have it), a full-screen mode, and shareable lyric cards (1:1, 4:5, 9:16 story). |
| **The Jam** | Listen together in real time, each person on their own account, with chat, reactions and host controls. Start one from the player bar. |
| **Connect** | Move playback between your own PCs with a gapless-feeling handoff, and control them from your phone's browser. |
| **Migrate from Spotify** | No song cap, nothing to pay. Optional two-way sync, off by default, with a preview, undo and safety guards. |
| **Windows-native** | Media keys and overlay, taskbar controls, tray, mini player, start with Windows, and your last song waiting when you reopen. |
| **Accounts** | Several Google and brand accounts, a default account, and removing ones you don't use. |
| **AI, if you want it** | A local MCP server so tools like Claude Desktop can read your listening stats and queue songs, always behind a consent prompt. |
| **Make it yours** | Themes, full QML skins with hot reload, and a music visualizer. |

The full walkthrough is in the **[user guide](docs/USER_GUIDE.md)**.

## Install

1. Download `Unrecorded-1.0.0-setup.exe` (per-user, no admin rights) or the portable zip from **[Releases](https://github.com/UnsignedCoder/unrecorded/releases/latest)**.
2. The installer isn't code-signed, so Windows SmartScreen says "Windows protected your PC": click **More info**, then **Run anyway**. Check the download against `SHA256SUMS`, or build it yourself from this source.
3. Sign in with your Google account inside the app. Native playback needs **YouTube Music Premium**; without it, the app uses YouTube's own player.

Requires 64-bit Windows 10 or 11 and the Microsoft Edge WebView2 Runtime (built into Windows 11) for signing in. The app checks once a day for a new release and only tells you; it never downloads or installs anything by itself.

## Performance

Measured on a Windows 11 laptop (i7, 16 threads, RTX 3050 Ti), Release builds. Details and methods: [`docs/PERFORMANCE.md`](docs/PERFORMANCE.md).

| What | Budget | Measured |
|---|---|---|
| Start to first frame (warm) | under 800 ms | **457–637 ms** (median 484 ms; was 1,359 ms before the startup rework) |
| Start to cached Home, fully shown | | **830–1,203 ms** |
| CPU while playing, window minimised | under 1 % | **0.17 %** of the machine |
| Memory while playing | minimised < 50 MB, visible < 180 MB | **14–38 MB** minimised, **165–170 MB** visible |
| Local search, 50,000 tracks | under 5 ms | **0.29 ms** per query |
| Listening stats, a year over 100,000 plays | under 200 ms | **44 ms** |
| Visualizer | 60 fps | **60 fps**, about +0.5 % CPU |
| Installer | under 30 MB | **28.5 MB**, Qt included |
| Jam server under load | doc SLOs | all SLOs met at **8,000** simulated listeners on one laptop |

## Quality and security

- **741 automated tests** for the engine and app (unit, page, QML interface and frame tests), plus **152 server tests** and end-to-end Jam and Connect tests against a real local server. All green for 1.0.
- **Security reviews of our own code** at every milestone and every update batch: for each feature, how comparable software was really exploited (deep-link injection, junction tricks, OAuth interception, WebSocket hijacking, pairing brute force, hand-rolled crypto mistakes, and more), and whether we're vulnerable the same way. Findings and fixes: [`docs/SECURITY.md`](docs/SECURITY.md).
- **Dependency gate:** every dependency is pinned and checked for CVEs and provenance before it's added ([`docs/DEPENDENCIES.md`](docs/DEPENDENCIES.md)), and `tools/cve-check.ps1` re-checks all pins against OSV.dev and npm audit before every installer build.
- **Your secrets stay put:** your session is encrypted on your PC (TPM-backed where available), never logged, and never leaves the engine. The YouTube player code runs in a locked-down sandbox with no network or file access.

## Run your own Jam server

The Jam and Connect use a small server. Two are built in (Europe and US), but anyone can run their own:

- **What it is:** [`server/jam`](server/jam), a single Node.js process with no database, shipped as a Docker image behind Caddy for TLS.
- **How:** [`docs/jam/JAM_OPERATIONS.md`](docs/jam/JAM_OPERATIONS.md) covers a VPS, Fly.io, a home server, or AWS ([`server/jam/deploy/aws`](server/jam/deploy/aws)).
- **In the app:** Settings → Jam server → Custom server, then paste the server's public key into **Server key** (`setup.sh --print-keys` prints it). The app then verifies the server's identity before it sends anything.

Everyone in a Jam must use the same server.

## Build from source

Windows with Visual Studio Build Tools (MSVC), CMake and Ninja; vcpkg and Qt 6.12.1 are set up by the scripts. Full guide: [`docs/BUILD.md`](docs/BUILD.md).

```powershell
. .\tools\dev-shell.ps1          # MSVC environment, CMake and Ninja on PATH
cmake --preset win-debug
cmake --build --preset win-debug
ctest --preset win-debug         # tests never touch your real profile
.\build\win-debug\app\Unrecorded.exe
```

Packaging (`tools/package.ps1`) builds the installer, the portable zip and `SHA256SUMS`.

## How it's built

| Folder | What's there |
|---|---|
| [`engine/`](engine) | The YouTube Music engine: pure C++23, no Qt. API client, stream resolver, decoder, audio output, library, lyrics, Jam and Connect clients |
| [`app/`](app) | The Qt Quick application: bridges, models, QML pages and the design system |
| [`cli/`](cli) | `ytm-cli`, a headless engine driver for development and tests |
| [`server/jam/`](server/jam), [`protocol/jam/`](protocol/jam) | The Jam and Connect server and their message schemas |
| [`tests/`](tests) | Unit, integration and QML tests with scrubbed fixtures |
| [`tools/`](tools) | Packaging, CVE check, drift meter, dev board and more |
| [`docs/`](docs) | Architecture and feature docs, with diagrams: start at the [docs index](docs/README.md) |

Good places to start: [architecture](docs/ARCHITECTURE.md), [engine API](docs/ENGINE_API.md), [Qt UI](docs/ui/QT_UI.md), [the Jam protocol](docs/jam/JAM_PROTOCOL.md), [design decisions](docs/DECISIONS.md) and [contributing](CONTRIBUTING.md).

## Disclaimer and licence

Unrecorded is an unofficial client and is not affiliated with, endorsed by or connected to Google or YouTube. Read [`DISCLAIMER.md`](DISCLAIMER.md).

Copyright (c) 2026 Unsigned Hub. Licensed under [PolyForm Noncommercial 1.0.0](LICENSE): free to use, fork, modify and share for any **noncommercial** purpose (personal use, study, hobby projects, research, nonprofits). **Commercial use is not permitted.** Third-party components keep their own licences ([`docs/DEPENDENCIES.md`](docs/DEPENDENCIES.md)).
