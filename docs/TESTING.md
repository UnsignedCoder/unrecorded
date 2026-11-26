# Testing

> **When to read this:** before writing tests, recording fixtures, running live tests, or checking a milestone exit.

```mermaid
flowchart TB
    subgraph Fast["Default: ctest --preset win-debug (CI)"]
        U["Unit tests<br/>GoogleTest, pure logic"]
        F["Fixture tests<br/>scrubbed InnerTube JSON → parsers"]
        Q["QML tests<br/>Qt Quick Test (Phase 6+)"]
        G["Golden images<br/>share cards (Phase 8)"]
    end
    subgraph Live["Deliberate: ctest --preset win-debug-live"]
        L["LIVE_* tests<br/>real account, rate-limited, self-reverting"]
    end
    subgraph Manual["Milestone exits"]
        M["App or ytm-cli session<br/>screenshots in local/"]
        D["drift-meter<br/>(lyrics, Jam)"]
        J["Jam FR integration<br/>load + chaos (P10/P11)"]
    end
    REC["tools/fixture-recorder → local/"] --> SCR["tools/fixture-scrubber"] --> F
```

## Layout and naming

- `tests/engine/<Feature>/<Thing>Tests.cpp` mirrors `engine/Public/<Feature>/`.
- `TEST(Suite, BehaviourInPlainWords)`. Name a test **`LIVE_…`** if it touches the network or the real account. `gtest_discover_tests` labels those `live`, and the default preset excludes them.
- ctest runs with `YTM_DESKTOP_HOME=<build>/tests/test-home`, so tests never touch the real `%APPDATA%`.

## Fixtures

1. `tools/fixture-recorder` saves raw responses to `local/fixtures/` (gitignored).
2. `tools/fixture-scrubber` replaces names, channel IDs, emails, avatars, tokens, cookies and visitorData with stable fakes, and writes the result to `tests/fixtures/`.
3. Review the scrubbed diff before committing. **Never commit an unscrubbed capture.**
4. The `YTM_TEST_FIXTURES_DIR` compile definition points tests at `tests/fixtures`.

### Player fixtures (3.2.5)

`ytm-cli record-player` saves the current `base.js` and the solver's outputs for fixed synthetic challenges as `local/fixtures/base_<id>.js` + `.pairs.json`. `base.js` is Google's code, so it stays in the gitignored `local/` and is never committed. `CipherSolver.FIXTURE_RecordedPlayersSolveToRecordedOutputs` re-prepares every recorded player (no disk cache, about 7 s each) and checks every pair. It skips when nothing is recorded (CI). Record each new player you meet, and run it after re-vendoring yt-dlp-ejs.

### QML tests (Qt Quick Test)

`ytm_qml_tests` runs `tests/qml/tst_*.qml` against the real `YtmDesktop` module: Router history and card routing, component behaviour (mouse and keyboard activation, accessible names, the slider seeking on release, the search field trimming input and clearing on Esc, toast expiry), and WindowChrome hit testing. It needs an **interactive desktop session**: the test window must be exposed. A minimised or locked session never exposes it, and Quick Test then waits for `windowShown`. CI's `windows-latest` runners have a desktop. The runner turns off CRT assert/abort dialogs, so a crash fails fast instead of hanging on a message box.

Assert behaviour, not positioner geometry: Column/Row lay out only when the window renders a frame.

## Golden images (8.6.3)

```mermaid
flowchart LR
    F["fixed data: lines, palette,<br/>generated artwork file"] --> C["ShareCard.qml in a QQuickView"]
    C --> R["ShareCardRenderer.Render (3×)"]
    R --> D{"vs tests/fixtures/golden/*.png"}
    D -- "≤ 0.5 % of pixels differ by > 24/255" --> OK["pass"]
    D -- "more" --> FAIL["fail"]
```

`ytm_lyrics_tests` (`GoldenCardAndMultiPageSave`) renders a 4:5 palette share card with fixed text, colours and a generated artwork file (no network, no engine) at 3× and compares it with `tests/fixtures/golden/share-card-palette-4x5.png`. The tolerance (a channel delta over 24 on at most 0.5 % of the pixels) absorbs antialiasing and driver differences but not a layout or colour change.

**Regenerate** after an intended visual change to the card, then look at the new PNG before committing it:

```powershell
$env:YTM_UPDATE_GOLDEN = "1"; .\build\win-debug\app\ytm_lyrics_tests.exe GoldenCardAndMultiPageSave; Remove-Item Env:YTM_UPDATE_GOLDEN
```

**Screenshots and frame timing:** set `YTM_SCREENSHOT_DIR` (keep it under the gitignored `local/`) and run `ytm_lyrics_tests ScreenshotsAndFrameTiming`: it renders the real lyrics view and share editor on a fixture document and logs frame timings (numbers in `docs/PERFORMANCE.md`). Without the variable the test is skipped.

## Live tests

- Run with `ctest --preset win-debug-live` and only when needed. All traffic goes through the engine `RateLimiter`.
- Mutating tests (like, playlist edits) must revert their change, even on failure (use a scope guard).
- `LrclibProvider.LIVE_FindsAWellKnownSong` talks to lrclib.net (public, no account, at most two requests). Lyrics fixtures (`tests/fixtures/synthetic/lyrics_timed_android.json`, `lrclib_get.json`, `lrclib_search.json`) keep the real response shapes and timings with synthetic text: no copyrighted lyrics in the repo. Raw captures from `ytm-cli record-as` stay in `local/`.

## Jam server tests (`server/jam`, Phase 10)

```mermaid
flowchart LR
    T["node --test<br/>(one process per file)"] --> S["startJamServer<br/>127.0.0.1, port 0,<br/>short timers"]
    T --> C["TestClient: ws + real Ed25519 key<br/>rest(): node:http"]
    C <--> S
    C --> V{"every frame:<br/>schema-valid?<br/>seq gap-free?"}
    S --> G{"gateway: outgoing<br/>frames schema-valid?"}
```

```powershell
cd server\jam
npm ci --ignore-scripts      # once (exact pins from package-lock.json)
npm run typecheck            # tsc --noEmit
npm test                     # unit, FR-01..FR-15 integration and security tests (~9 s)
node --test test/fr/fr09-12-lifecycle.test.ts                      # one file
node --test --test-name-pattern="FR-09" "test/**/*.test.ts"        # by name
npm run gen:check            # generated protocol types match the schemas
docker build -f server/jam/Dockerfile --target test .              # same suite on the image's Node 26 LTS (from the repo root)
```

- **No mocks** (doc §17): each test starts a real server on an ephemeral localhost port and talks to it with real WebSocket clients (`ws`) holding real Ed25519 keys and real HTTP requests. The grace period, idle TTL, sweeper, handshake timeout and rate limits are configurable, so the tests run the production logic with short timers.
- `test/helpers.ts`: `startServer(overrides)`, `roomWith(server, guests)`, `TestClient.Join(...)` (runs the challenge/hello handshake), `Next`/`Saw`/`Reply` (poll with a timeout, never a fixed sleep), `teardown`. Every frame a `TestClient` receives is validated against the schemas and checked for seq gaps (from the first snapshot); `teardown` fails the test on any violation, and the gateway also counts invalid outgoing frames. A root `after()` hook closes servers a failed test left open.
- The REST helper uses `node:http`, not `fetch`: undici refuses the WHATWG "bad ports", and an ephemeral port lands on one now and then (it caused the only flakes seen).
- Layout: `test/unit/` (validator, schemas and examples, generator check, token buckets, text cleaning, lock, Bus order, store copies, crypto, source hygiene), `test/fr/` (one file per FR group, named after the FRs), `test/security.test.ts` (one test per M10 finding).
- Before committing changes to the server, run the whole suite **10 times in a row** (it touches timers and sockets): `for ($i=1; $i -le 10; $i++) { npm test | Select-String "^ℹ (pass|fail)" }`. Results of 2026-11-26: 76 tests, 10/10 runs green after the bad-port fix.

## Concurrency tests

Any test touching threads (TaskPool, EventBus, RangeFetcher, Player, ring buffers) must pass **100 consecutive repeats** before commit:

```powershell
$env:YTM_DESKTOP_HOME="$env:TEMP\ytm-repeat"; .\build\win-debug\tests\ytm_engine_tests.exe --gtest_filter=RangeFetcher*:TaskPool* --gtest_repeat=100
```

Never assert after a fixed `sleep`. Poll for the condition with a timeout (`Eventually(...)`). A 20x repeat run is what exposed the RangeFetcher publication race (Phase 4).

## Definition of Done (testing part)

- New logic has unit tests, and new parsers have fixture tests.
- `ctest --preset win-debug` is green.
- The feature was exercised for real (app or `ytm-cli`) and the result checked.

## Manual session script (M7 onward)

_To be written in Phase 7: browse → play → queue edits → like → add to playlist → search in a playlist → settings → offline check._

## Dev board

`tools/devboard/index.html` is a local dashboard of tests, security findings, roadmap progress, commits and dependency audits. Double-click it to open it in a browser; it reads `tools/devboard/data.js` from disk and makes no network requests.

```mermaid
flowchart LR
  ctest[ctest log + Qt JUnit] --> exp[export.py]
  sec[docs/security/findings.json] --> exp
  road[docs/ROADMAP.md] --> exp
  git[git history + worktrees] --> exp
  deps[docs/DEPENDENCIES.md] --> exp
  exp --> data[data.js] --> board[index.html polls every 6 s]
```

- `.\tools\devboard\refresh.ps1` re-reads the last test run, git and docs.
- `-RunTests` runs every unit, app and QML test first.
- `-Watch 20` keeps refreshing; an open board animates what changed (new lights, flipped statuses, counters).
- Security findings live in `docs/security/findings.json`: add or update an entry whenever a finding is opened or fixed.
