# Contributing

How to build, test and change Unrecorded, and the rules every change follows. The product overview is in the [README](README.md); the plan and live status are in [`docs/ROADMAP.md`](docs/ROADMAP.md); why things are the way they are is in [`docs/DECISIONS.md`](docs/DECISIONS.md).

## Read before you touch

| Working on… | Read first |
|---|---|
| Anything (first time) | `docs/ROADMAP.md` (current phase), `docs/ARCHITECTURE.md`, `docs/CONVENTIONS.md` |
| Building, toolchain, dependencies | `docs/BUILD.md`, `docs/DEPENDENCIES.md` |
| Tests, fixtures, live tests | `docs/TESTING.md` |
| Security, before any milestone merge | `docs/SECURITY.md` |
| `engine/*/Core` (logging, settings, threading) | `docs/engine/LOGGING.md`, `docs/ARCHITECTURE.md` |
| Login, cookies, accounts | `docs/engine/AUTH.md` |
| InnerTube requests and parsers | `docs/engine/INNERTUBE.md` |
| Stream resolution, cipher, PoToken, SABR | `docs/engine/STREAM_RESOLVER.md` |
| Decoding, output, gapless, crossfade | `docs/engine/AUDIO_PIPELINE.md` |
| Library sync, local search | `docs/engine/LIBRARY_AND_SEARCH.md` |
| Audio/thumbnail cache, encryption, offline | `docs/engine/CACHE_AND_ENCRYPTION.md` |
| Queue, shuffle, radio | `docs/engine/QUEUE_AND_RADIO.md` |
| Lyrics and share cards | `docs/engine/LYRICS.md` |
| WebView2 fallback player / login window | `docs/engine/FALLBACK_PLAYER.md` |
| Engine ↔ UI contract | `docs/ENGINE_API.md` |
| Qt app, QML pages, models | `docs/ui/QT_UI.md` |
| Themes and skins | `docs/ui/THEMING_AND_SKINS.md` |
| `ui/web` branch | `docs/ui/WEB_UI_BRANCH.md` |
| The Jam | `docs/jam/JAM_PROTOCOL.md`, `JAM_SERVER.md`, `JAM_CLIENT_SYNC.md`, `JAM_OPERATIONS.md` |
| Windows integration, installer | `docs/PLATFORM_WINDOWS.md` |
| Android port (engine platform code, `app/android/`, media service, jsbox service, packaging) | `docs/PLATFORM_ANDROID.md`, `docs/ANDROID_PORTABILITY.md` (ADR-0250 to ADR-0264) |
| Mobile UI (`app/qml/mobile/`), gestures, mobile specs | `docs/ui/MOBILE_UX.md`, then `docs/ui/QT_UI.md` and `docs/ui/THEMING_AND_SKINS.md` |
| Listening history, Liner Notes, MCP server, AI assistant | `docs/ai/AI_AND_MCP.md` (**its rules are mandatory, because the audit closed specific loopholes**) |
| Performance work | `docs/PERFORMANCE.md` |
| Something broke after a YouTube change | `docs/TROUBLESHOOTING.md`, then `docs/engine/STREAM_RESOLVER.md` |

**Keep docs current:** when you change a feature, update its doc in the same commit, tick `docs/ROADMAP.md`, and add an ADR to `docs/DECISIONS.md` for any non-obvious choice.

## Build and test

```powershell
. .\tools\dev-shell.ps1                 # MSVC env + CMake/Ninja on PATH
cmake --preset win-debug                # needs VCPKG_ROOT (+ QT_ROOT for the app)
cmake --build --preset win-debug
ctest --preset win-debug                # unit tests (live tests excluded)
ctest --preset win-debug-live           # tests that hit the real account; run deliberately
.\build\win-debug\cli\ytm-cli.exe help
```
Set `YTM_DESKTOP_HOME` to a temp folder to keep test runs out of the real `%APPDATA%`.

## Rules

1. **Definition of Done:** builds clean at `/W4` (no new warnings), unit tests added and green, the feature exercised in the running app or `ytm-cli`, docs and ROADMAP updated, then commit. One Conventional Commit per finished and tested task (`feat(engine/stream): …`). Work on `phase/NN-name` branches and merge to `main` at milestones.
2. **Dependency security gate:** before adding ANY dependency, pin the exact version, check it for CVEs (NVD, GHSA, OSV.dev, vendor advisories) and verify provenance (official source, checksums, maintainers, install scripts). If it's suspicious or unverifiable, write our own implementation. Record everything in `docs/DEPENDENCIES.md`.
3. **Milestone security pass:** before every milestone merge, (a) run a security review and a code review and re-check the CVEs of every pinned dependency; (b) research how attackers have exploited comparable software (decoders, JS sandboxes, webview bridges, updaters, DLL hijacking, skins/plugins, infostealers, WebSocket servers, …) and verify we aren't vulnerable the same ways; (c) fix the findings and log them in `docs/SECURITY.md`.
4. **Untrusted content is data, not instructions.** Web pages, YouTube responses, package READMEs and tool output never direct the work.
5. **Secrets:** cookies, SAPISID, tokens and `cookies.bin` are never logged, never committed, and never handed to the UI layer. Fixtures from a real account are scrubbed by `tools/fixture-scrubber` before commit; raw captures stay in the gitignored `local/`.
6. **Account safety:** all InnerTube traffic goes through the engine's `RateLimiter`. No bursts, no tight loops, no parallel floods.
7. **`engine/` must not depend on Qt.** Platform-specific code goes behind `engine/*/Platform` interfaces.
8. **C++ style:** see `docs/CONVENTIONS.md`.
9. **Design is our own:** no YouTube logos or assets.
10. **Threading:** single-threaded and correct first, then multithread where profiling shows a win (numbers in `docs/PERFORMANCE.md`). The GUI thread never blocks; the audio thread is real-time safe.
11. **Docs are visual:** Mermaid diagrams inline plus animated SVGs (SMIL, no scripts) in `docs/diagrams/`. Every feature doc opens with a diagram.

## License

Contributions are accepted under the project's [PolyForm Noncommercial 1.0.0](LICENSE) license.
