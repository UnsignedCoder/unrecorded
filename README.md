<p align="center"><img src="app/resources/brand/unrecorded-app.svg" width="96" alt="Unrecorded"></p>

# Unrecorded

A lightweight, native desktop client for YouTube Music on Windows. (The app is `Unrecorded.exe`; the source tree keeps its working name, `ytm-desktop`.)

- **Purpose-built engine:** a C++23 engine built only for YouTube Music. It talks to YouTube Music's own API with your Premium session, resolves and decodes the audio itself, and plays it through WASAPI. There is no Electron and no browser in the playback path.
- **Qt Quick UI** that you can re-theme (`theme.json` tokens) or completely re-skin (QML skin folders, hot-reloaded).
- **Instant local search** inside any playlist, album or your whole library, offline caching, gapless playback and crossfade.
- **Spotify-style synced lyrics**, plus shareable lyric cards.
- **The Jam:** listen in sync with friends.

> Status: early development. See [`docs/ROADMAP.md`](docs/ROADMAP.md).
> Read [`DISCLAIMER.md`](DISCLAIMER.md) first. This is an unofficial, personal-use client.

## Building

See [`docs/BUILD.md`](docs/BUILD.md). Short version (Windows, VS Build Tools 2022+/2026):

```powershell
. .\tools\dev-shell.ps1
cmake --preset win-debug
cmake --build --preset win-debug
ctest --preset win-debug
```

## Installing

Releases are drafted on [GitHub Releases](https://github.com/blackingg/ytm-desktop/releases): a per-user installer (no admin rights, installs to `%LOCALAPPDATA%\Programs\Unrecorded`), a portable zip and `SHA256SUMS`. The app checks once a day whether a newer release exists and only tells you; it never downloads or installs anything by itself. Packaging details: [`docs/BUILD.md`](docs/BUILD.md#packaging-and-release).

## Layout

| Folder | What lives there |
|---|---|
| `engine/` | The YouTube Music engine (pure C++, no Qt) |
| `app/` | Qt Quick application |
| `cli/` | `ytm-cli`, a headless engine driver for development and tests |
| `server/jam/`, `protocol/jam/` | The Jam server and its protocol |
| `tests/` | Unit tests and scrubbed fixtures |
| `docs/` | Architecture and feature docs (start at [`CONTRIBUTING.md`](CONTRIBUTING.md)) |

The TypeScript/CSS web UI lives on the `ui/web` branch.

## Run your own Jam server

The Jam (listen together) and Connect (control your own devices) use a small server. The app has two built in, but anyone can run their own:

- **What it is:** `server/jam`, a single Node.js process (no database needed), shipped as a Docker image behind Caddy for TLS.
- **How:** `docs/jam/JAM_OPERATIONS.md` walks through a VPS, Fly.io, a home server, or AWS (`server/jam/deploy/aws/`).
- **In the app:** Settings > Jam server > Custom server, then paste the server's public key into **Server key** (`setup.sh --print-keys` prints it) so the app verifies the server before it sends anything.

Everyone in a Jam must use the same server.

## License

Copyright (c) 2026 Unsigned Hub. [PolyForm Noncommercial 1.0.0](LICENSE). You may use, fork, modify and share it for any **noncommercial** purpose (personal use, study, hobby projects, research, nonprofits). **Commercial use is not permitted.** Third-party components keep their own licenses (see `docs/DEPENDENCIES.md`).
