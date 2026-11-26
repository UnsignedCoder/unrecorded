# ytm-desktop

A lightweight, native YouTube Music desktop client for Windows.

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

## License

[PolyForm Noncommercial 1.0.0](LICENSE). You may use, fork, modify and share it for any **noncommercial** purpose (personal use, study, hobby projects, research, nonprofits). **Commercial use is not permitted.** Third-party components keep their own licenses (see `docs/DEPENDENCIES.md`).
