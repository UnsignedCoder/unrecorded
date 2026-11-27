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

1. The fixture recorder is `ytm-cli record <endpoint> <json> <name>`: it saves the raw response to `local/fixtures/<name>.json` (gitignored).
2. The fixture scrubber is `ytm-cli scrub <in> <out>` (`FixtureScrubber`): it replaces names, channel IDs, emails, avatars, tokens, cookies and visitorData with stable fakes.
3. Review the scrubbed diff before committing. **Never commit an unscrubbed capture.**
4. The `YTM_TEST_FIXTURES_DIR` compile definition points tests at `tests/fixtures`.

### Recorded parser fixtures (2.3)

`tests/fixtures/recorded/` holds one real signed-in WEB_REMIX response per read parser (2.3.1 to 2.3.12, recorded 2026-11-26), checked by `RecordedFixtures.*`. After `ytm-cli scrub` each capture was shrunk: at most 6 rows per list (plus a trailing continuation), tracking blobs and `responseContext` dropped, menus cut to the library and "Remove from history" items, every long opaque token (feedback, continuation, params) replaced by a `<KEY>_SYNTHETIC_<n>` stand-in because those protobufs can be bound to the account, library playlist titles renamed `Playlist N`, and the lyric text replaced by synthetic lines. Before committing, grep the files for the account's display name, handle, channel id, emails, `SAPISID`, cookies and `visitorData`.

The shrink pass was a one-off script, not yet part of the repo. TODO: move it into `FixtureScrubber` (a `--shrink` option on `ytm-cli scrub`) before the next re-recording.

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
- **Where the session comes from:** the live tests run without `YTM_DESKTOP_HOME`, so `Paths` resolves to the real profile and `LiveTest::Open` (`tests/engine/InnerTube/LiveSession.h`) loads the DPAPI-protected `cookies.bin` that `ytm-cli login` saved. Without it the InnerTube live tests skip. The cookies stay inside `InnerTubeClient` and are never printed.
- Every InnerTube live test prints `[live] <test>: N request(s)` (from `InnerTubeClient::GetRequestCount`) and fails above its budget.

```mermaid
flowchart LR
    R["read the original state"] --> S{"restorable exactly?"}
    S -- "no (already liked, saved,<br/>subscribed, or the track is<br/>already in history)" --> SK["GTEST_SKIP: leave it alone"]
    S -- yes --> G["arm RevertGuard"] --> M["mutate, read back, assert"]
    M --> B["restore, read back"] --> D["dismiss the guard"]
    M -. "assertion fails" .-> GR["guard restores on scope exit"]
```

| Test | Requests (run of 2026-11-26) | What it touches |
|---|---|---|
| `LiveParsers.LIVE_HomeAndOneContinuation` (2.3.1) | 2 | read only |
| `LiveParsers.LIVE_ExploreNewReleasesChartsAndMoods` (2.3.2) | 3 | read only |
| `LiveParsers.LIVE_LibraryTabs` (2.3.3) | 5 | read only |
| `LiveParsers.LIVE_LikedSongsFirstPage` (2.3.4) | 1 | read only |
| `LiveParsers.LIVE_HistoryRowsHaveRemoveTokens` (2.3.5) | 1 | read only |
| `LiveParsers.LIVE_LargePlaylistFollowsThreeContinuations` (2.3.6) | 4 | read only; a public 4,805-track playlist, 3 continuation batches (the full walk is CollectionStore's and LibrarySync's) |
| `LiveParsers.LIVE_Album` / `LIVE_Artist` (2.3.7, 2.3.8) | 1 + 1 | read only |
| `LiveParsers.LIVE_SearchFilterAndSuggestions` (2.3.9) | 3 | read only |
| `LiveParsers.LIVE_WatchNextThenLyrics` (2.3.10, 2.3.11) | 2 | read only (lyric text is never printed) |
| `LiveParsers.LIVE_GetQueue` (2.3.12) | 1 | read only |
| `LiveMutations.LIVE_RateTrackLikeDislikeRemoveLike` (2.4.1) | 7 | `kJQP7kiw5Fk`: like, dislike, back to the original rating; skips if it was liked (re-liking would move it in Liked music) |
| `LiveMutations.LIVE_PrivatePlaylistCreateEditDelete` (2.4.2, 2.4.3) | 9 | a PRIVATE "Unrecorded test (safe to delete)" playlist: add 3, move, remove by `setVideoId`, delete |
| `LiveMutations.LIVE_AlbumLibraryAddRemove` (2.4.4) | 5 | album `MPREb_dcYZhAh5urI` saved and removed; skips if already saved |
| `LiveMutations.LIVE_SubscribeUnsubscribeArtist` (2.4.5) | 5 | artist `UCwZEU0wAwIyZb4x5G_KJp2w` subscribed and unsubscribed; skips if already subscribed |
| `LiveMutations.LIVE_RemoveOwnHistoryEntry` (2.4.6) | 6 | one reported play of `0125n60K-z8`, then that entry removed. Skips unless the whole history fits one page and the track is not in it, so it never removes a real entry |

Run the mutation tests one at a time (`ctest --preset win-debug-live -R LiveMutations.<name> -V`), and read the `[live]` lines: a `revert … FAILED` line means the account needs a manual fix. YTM applies a subscription and a history removal with a lag of seconds, which the tests wait for (3 s, and 5 s then 15 s).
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

## Jam scale-out tests (Phase 11)

```mermaid
flowchart LR
    subgraph SPLIT["npm run test:split (Docker)"]
        R1[("throwaway Redis<br/>pinned image, random password")]
        P1[("throwaway Postgres<br/>db/init roles")]
        PX["in-test proxy<br/>(plays HAProxy)"] --> G1["gateway"] & G2["gateway"]
        PX --> O1["orchestrator"]
        G1 & G2 & O1 & O2["orchestrator"] --> R1
    end
    subgraph STACK["dev compose stack"]
        LT["loadtest/harness.ts<br/>(container on jam_public)"] --> HA["HAProxy"] --> GWS["2 or 4 gateways"] & ORS["2 orchestrators"]
        CH["chaos/run.ts<br/>(host)"] --> TX["Toxiproxy"] --> HA
        CH -. "docker kill / start" .-> GWS
    end
```

**Split suite** (11.1 to 11.5, 11.7.1): the FR and security suites run again against two gateways and two orchestrators on a real Redis, with WebSocket upgrades alternating between gateways so every room spans both, plus `test/split/` (key layout, write-ahead buffer and stale reads, reconstruction from a local copy and from a roll call, the gateway reaper, flags, draining, Postgres migrations, roles and the worker). Three edge-socket tests are skipped there because the in-test proxy distorts them (the edge code is the same in every role).

```powershell
cd server\jam
npm run test:split           # starts Redis and Postgres containers, runs, removes them (~2 min)
$env:JAM_TEST_REDIS='127.0.0.1:6390'; $env:JAM_TEST_REDIS_PASSWORD='...'; npm run test:split   # reuse a running Redis
```

`npm test` alone skips the Redis and Postgres tests (11 skipped). Results 2026-11-27: `npm test` 89 pass / 11 skipped; `npm run test:split` 61 pass / 7 skipped.

**Load test** (11.8): needs the dev stack with the load-test limits (one harness address opens thousands of sockets and creates hundreds of rooms):

```powershell
cd server\jam
node deploy/make-secrets.ts
$env:JAM_MAX_CONNECTIONS_PER_IP='20000'; $env:JAM_MAX_CONNECTIONS='8000'; $env:JAM_REST_BUCKET='100000,100000'
$env:JAM_CREATE_ROOM_BUCKET='1000,100'; $env:JAM_LB_MAX_CONN_PER_IP='20000'; $env:JAM_LB_MAX_REQ_PER_10S='10000000'; $env:JAM_LOG_LEVEL='warn'
docker compose -f deploy/compose.yaml --profile scale up -d --build      # 4 gateways + 4 orchestrators for the full size
docker run --rm --network jam_public --ulimit nofile=200000:200000 `
  -e JAM_LT_URL=http://haproxy:8080 -e JAM_LT_ROOMS=200 -e JAM_LT_CLIENTS=10000 -e JAM_LT_RAMP_S=120 -e JAM_LT_STEADY_S=300 `
  -e JAM_LT_OUT=/out/load.json -v "${PWD}:/app/server/jam:ro" -v "${PWD}/loadtest/results:/out" -w /app/server/jam `
  node:26.13.1-alpine3.23@sha256:39d8c143e60e99ae98f014bebea1e72fc96d3c9bdf9504bc3a27af5c05bfa39f node loadtest/harness.ts
```

The harness runs in a container on the stack's public network (Windows port forwarding is not part of the system under test), prints the SLO table and exits non-zero on a miss. Results and the numbers per size: JAM_OPERATIONS.md, "SLOs". Restore the normal limits afterwards (`docker compose ... up -d` without the variables).

**Chaos** (11.9), from the host, with the stack up and the chaos profile:

```powershell
docker compose -f deploy/compose.yaml --profile chaos up -d toxiproxy
node chaos/run.ts                         # all four, or name them: blackhole redis-kill host-quit gateway-kill
```

Each scenario prints its checks and writes `chaos/results/<name>.json`. `gateway-kill` runs the load harness (2,000 clients by default, `JAM_CHAOS_CLIENTS`) and kills the busiest gateway (by `jam_ws_connections` in Prometheus) mid-run, then starts it again; `redis-kill` kills whichever Redis Sentinel calls primary and starts it again afterwards.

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
