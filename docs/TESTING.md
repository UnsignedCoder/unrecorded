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
- `TEST(Suite, BehaviourInPlainWords)`. Name a test **`LIVE_…`** if it touches the network or the real account. `gtest_discover_tests` labels those `live`, and the default preset excludes them. `ytm_engine_tests` has its own `main()` (`tests/common/LiveTestMain.cpp`) that also drops every `LIVE_*` test from the gtest filter unless `YTM_TESTS_USE_REAL_PROFILE=1` is set, so a broad `--gtest_filter` or a `ctest --rerun-failed` that lost `-LE` can't reach YouTube.
- Tests never touch the real `%APPDATA%` (ADR-0214). `tests/common/TestHomeGuard.cpp` is linked into every test runner and runs before `main()`: unless `YTM_DESKTOP_HOME` is already set (a deliberate choice) or `YTM_TESTS_USE_REAL_PROFILE=1` is set for a deliberate live run (selecting `LIVE_` tests alone is not enough), it points `YTM_DESKTOP_HOME` at a home of the process's own, `<root>\p<pid>`, created empty and removed at exit (`YTM_TESTS_KEEP_HOME=1` keeps it). Scratch fixtures go in the same home through `Testing::TestTempDir(name)` (`tests/common/TestTempDir.h`), never a shared `%TEMP%` path. ctest sets `<root>` with `YTM_TEST_HOME_ROOT=<build>/…/test-home`; by hand it is `%TEMP%\ytm-tests-home`. Homes left by a crashed process are pruned by the next run (junctions are unlinked, never followed). ctest runs every gtest case as its own process in parallel, so before this one case's `queue.json`, settings or page cache could land in another's (`EngineApi.QueueSurvivesARestart` and `ytm_page_frame_tests` failed under the full parallel run and passed alone).

```mermaid
flowchart LR
    C["ctest -j"] -->|YTM_TEST_HOME_ROOT| P1["test process A"] & P2["test process B"]
    P1 --> H1["test-home\p1234 (own queue, settings, caches)"]
    P2 --> H2["test-home\p5678"]
    H1 -. "removed at exit" .-> X["(gone)"]
```
- QML tests that assert something the pointer could undo use a switch on the component instead of hoping the desk's real mouse stays still: the full-screen lyrics player's `pointerTracking: false` makes hides deterministic (`tst_fullscreen_lyrics.qml::test_playerAutoHidesButNotWithFocus`), and pointer-driven shows are asserted with it on, where real motion can only help.

## Fixtures

1. The fixture recorder is `ytm-cli record <endpoint> <json> <name>`: it saves the raw response to `local/fixtures/<name>.json` (gitignored).
2. The fixture scrubber is `ytm-cli scrub <in> <out> [identity...]` (`FixtureScrubber`): it replaces the account's name, handle, e-mail, avatar and own channel id (a `channelId`/`browseId` inside the account header or an account switcher row; artist channel ids are catalogue data and stay), tokens, cookies and visitorData with stable fakes. Every name or handle it finds, and every `identity` argument, is then removed from all other strings too, ignoring ASCII case and longest first. A capture without the account header (a library page, a playlist) can't tell the scrubber who the user is: pass the display name, handle and channel id as `identity` arguments.
3. Review the scrubbed diff before committing. **Never commit an unscrubbed capture.**
4. The `YTM_TEST_FIXTURES_DIR` compile definition points tests at `tests/fixtures`.

### Recorded parser fixtures (2.3)

`tests/fixtures/recorded/` holds one real signed-in WEB_REMIX response per read parser (2.3.1 to 2.3.12, recorded 2026-11-26), checked by `RecordedFixtures.*`. After `ytm-cli scrub` each capture was shrunk: at most 6 rows per list (plus a trailing continuation), tracking blobs and `responseContext` dropped, menus cut to the library and "Remove from history" items, every long opaque token (feedback, continuation, params) replaced by a `<KEY>_SYNTHETIC_<n>` stand-in because those protobufs can be bound to the account, library playlist titles renamed `Playlist N`, and the lyric text replaced by synthetic lines. Before committing, grep the files for the account's display name, handle, channel id, emails, `SAPISID`, cookies and `visitorData`.

The shrink pass was a one-off script, not yet part of the repo. TODO: move it into `FixtureScrubber` (a `--shrink` option on `ytm-cli scrub`) before the next re-recording.

### Assistant: fake provider and fuzzing (13.7, 13.10)

No real API key is used in tests and none is created. `tests/engine/Assistant/FakeLlmServer.h` is a tiny HTTP/1.1 server on 127.0.0.1 (ephemeral port) that replays scripted responses chunk by chunk: SSE streams in the shapes the Anthropic Messages API and OpenAI-compatible servers send (text and thinking deltas, `input_json_delta` tool input, usage, stop reasons, `error` events, `[DONE]`), plus 307/429/529 replies. Because it is loopback, the assistant's real transport path runs (`HttpClient` with `bAllowLoopbackHttp`, streaming sink, idle timeout, no redirects).

| Suite | What it pins |
|---|---|
| `SseParser.*` | WHATWG SSE rules, line endings split across chunks, BOM, caps as sticky errors, linear time on a 200 KB line in 1-byte chunks, a 3,000-round deterministic fuzz (whole vs. chunked parsing must agree) |
| `AssistantAdapters.*`, `AssistantEndpoint.*` | decoders and request shapes for both wire formats; the https / literal-loopback rule |
| `AssistantKeys.*`, `AssistantText.*`, `AssistantMarkdown.*`, `AssistantSpend.*` | key storage and redaction, invisible-character stripping and quoting, safe rendering and link rules, spend caps |
| `AssistantSession.*` | the tool loop, tool cap, quoted tool output, retry-after, refused redirects, spend stop, cancel, local-only |
| `AssistantConsent.*` | the assistant against the **real** ToolRegistry, MusicToolset and ConsentGate: a denied write leaves the queue alone, an allowed one applies, no presenter means refused; the MCP prompt-injection catalogue (`tests/fixtures/synthetic/mcp/injection_catalogue.json`) reaches the model only as quoted data |
| `AssistantService.*`, `LinerNotes.*` | gates (off by default, consent, key, local-only, consent reset on a new address), persisted settings without secrets; story cards and narrative cleaning |
| `ytm_assistant_ui_tests` | the QML bridge and Liner Notes model; card layout measured without rendering; the 3× export skips without an exposed window |

**libFuzzer.** `-DYTM_BUILD_FUZZERS=ON` builds `ytm_fuzz_sse` (`tests/fuzz/SseParserFuzz.cpp`, MSVC `/fsanitize=fuzzer /fsanitize=address`, seeds in `tests/fuzz/corpus/sse`, stored byte-exact by a `-text` rule in `.gitattributes` so their CR and CRLF line endings survive checkout). Run it with the MSVC ASan runtime on PATH: `ytm_fuzz_sse.exe -max_total_time=60 tests\fuzz\corpus\sse`. 2026-11-27: 331,824 runs in 61 s, no crash or sanitizer report. The same option builds `ytm_fuzz_mp4` (`tests/fuzz/Mp4SampleReaderFuzz.cpp`), the MP4 sample reader in front of AMediaCodec (14.1.5): `ytm_fuzz_mp4.exe -max_total_time=60 -max_len=65536`. 2026-12-30: 99,832 runs in 61 s from three seeds written by `Mp4TestFile.h` (indexed, unindexed with an edit list, and sample tables), no crash or sanitizer report. Its always-on stand-in is `Mp4SampleReaderFuzz.DeterministicMutationsNeverCrashOrMisbehave` (docs/engine/AUDIO_PIPELINE.md).

**Live calls** need the user's own key (AI_AND_MCP.md §3 "Adding an API key"); there is no LIVE_ assistant test in the suite.

### Player fixtures (3.2.5)

`ytm-cli record-player` saves the current `base.js` and the solver's outputs for fixed synthetic challenges as `local/fixtures/base_<id>.js` + `.pairs.json`. `base.js` is Google's code, so it stays in the gitignored `local/` and is never committed. `CipherSolver.FIXTURE_RecordedPlayersSolveToRecordedOutputs` re-prepares every recorded player (no disk cache, about 7 s each) and checks every pair. It skips when nothing is recorded (CI). Record each new player you meet, and run it after re-vendoring yt-dlp-ejs.

### QML tests (Qt Quick Test)

`ytm_page_frame_tests` (ADR-0188) renders a real ShelfPage in a window and compares consecutive grabbed frames across opening a cached page, an identical refresh and a changed one (motion off; a fake artwork provider). Like `ytm_qml_tests` it needs an exposed window. `YTM_SCREENSHOT_DIR` writes every frame as PNG; `YTM_FRAMES_OLD_LOADER=1` shows the old Loader behaviour for comparison.

`ytm_qml_tests` runs `tests/qml/tst_*.qml` against the real `YtmDesktop` module: Router history and card routing, component behaviour (mouse and keyboard activation, accessible names, the slider seeking on release, the search field trimming input and clearing on Esc, toast expiry), and WindowChrome hit testing. It needs an **interactive desktop session**: the test window must be exposed. A minimised or locked session never exposes it, and Quick Test then waits for `windowShown`. CI's `windows-latest` runners have a desktop. The runner turns off CRT assert/abort dialogs, so a crash fails fast instead of hanging on a message box. `tst_accessibility.qml` (9.8) tabs through a title bar + sidebar + shelf shell and checks every stop has an accessible name, that a shelf is one Tab stop moved with the arrows, that focus rings follow keyboard (not mouse) input, that Enter activates buttons and that Space stays with focused controls.

If popups never open, pages stay on their placeholder or `windowShown` never comes although the session is unlocked, the display is probably not presenting frames (monitor asleep): the threaded render loop then stops advancing animations and asynchronous loads. Run with `QSG_RENDER_LOOP=basic` (seen 2026-11-26; the same tests fail the same way on an older build).

**Crash test (9.9).** `CrashReporter.WritesAReportForEachKindOfCrash` re-runs `ytm_engine_tests` as a child (`--gtest_filter=CrashReporter.CrashChild --gtest_catch_exceptions=0`, mode and folder in `YTM_CRASH_TEST_MODE` / `YTM_CRASH_TEST_DIR`) with error dialogs off, crashes it four ways and checks each `crash-*.txt`. The app has no crash command.

**Links and Android crashes (14.2.4, 14.2.5).** `ytm_link_tests` runs `LinkIntake` and `LinkInbox` on the desktop: the strict VIEW path, link extraction from shared text, search suggestions, the cold-start inbox, every file in `tests/fuzz/corpus/links` (one link or shared text per file; add a file for each new case) and 20 000 seeded mutations of them, checking that every accepted link also parses in `LinkRouter`. `CrashTraceTests` (in `ytm_engine_tests`) builds tombstones with a small protobuf writer and mutates them 5 000 times. `tst_mobile_links.qml` checks that only page links act without a tap. On the emulator (debug APK, no phone): `adb shell am start -a android.intent.action.VIEW -d 'unrecorded://…'`, `am start -a android.intent.action.SEND -t text/plain --es android.intent.extra.TEXT '…'`, and `am start -n com.unsignedhub.unrecorded/.MainActivity -a com.unsignedhub.unrecorded.action.TEST_CRASH --es kind java|native`; after a restart, Settings > About counts the reports in `files/crash` (`run-as com.unsignedhub.unrecorded ls files/crash`). `ui-check.ps1` opens the bundle's share sheet through the UiCheck `diagnostics` action.

**Live a11y probe.** A UI Automation script (`System.Windows.Automation` from PowerShell) can list the running app's focusable elements and their names, and press Tab by posting `WM_KEYDOWN` to the app's own window (nothing goes to the window in front). Always start the app with a throwaway `YTM_DESKTOP_HOME` and close it afterwards.

Assert behaviour, not positioner geometry: Column/Row lay out only when the window renders a frame.

**Phone shell (14.5).** `tst_mobile_components.qml` and `tst_mobile_shell.qml` test the phone components and shell at 412×915 dp with made-up content (`MDemoContent`, `MDemoPlayer`) and a simulated platform (`MobilePlatform.simulate`, reset in `cleanup()`). They cover per-tab back stacks, the Back order, size classes, insets, predictive back, sheets (drag, detents, focus in and out), the 48 dp hit-area walk, and no clipped text at 200 % font. `tst_mobile_firstrun.qml` covers the first run (14.5.7): the three steps, Back, Skip, sign-in success and failure, the data choices written to Settings, the tips that follow the system, and the shell only after it is done. Lessons from writing them:
- Drag with the helpers `slowDrag` and `fling`. Synthetic events have tiny timestamps, so `centroid.velocity` is meaningless; components measure speed on the wall clock (`MVelocity`). Map points to the TestCase once: an item that moves under the pointer feeds back into the drag.
- `tryCompare` evaluates its expected value once. For geometry that settles, use `tryVerify(() => near(...))`.
- `MPageStack` syncs on the next turn. Wait with `settled(shell)`, which also covers a pending sync. Wait for the first frame (`waitForRendering`) before reading positions, and for a sliding panel to finish before clicking in it.
- A closure created in a delegate dies with the delegate. Undo actions live at page scope.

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


## MCP and stats tests (Phase 13)

| Suite | What it proves |
|---|---|
| `StatsService.*` | Ranges, discovery, streaks, personality, multi-artist credit, AI-play exclusion, incognito never reaches stats, the 100k-play budget (asserted at 200 ms in release, loose in debug) |
| `McpCore.GoldenTranscript` | MCP 2025-11-25 conformance from `tests/fixtures/golden/mcp/core.transcript`: `->` lines are sent, `<-` lines must be the next message (JSON-equal), `--` asserts silence. Covers negotiation, ping, pagination, errors, progress, cancellation and every refused method |
| `McpCore.FuzzFramingNeverCrashesAndAlwaysAnswersWellFormed` | 20,000 mutated messages (fixed seed): no crash, every reply valid JSON-RPC. This is the deterministic stand-in for a libFuzzer target over `McpSession::HandleMessage` |
| `ConsentGate.*`, `ToolRegistry.*`, `OutputSanitizer.*` | Lock, timeout, lockout, grants and budgets, Jam rules; schema checks on input and output; sanitisation |
| `MusicTools.*` | The MVP tool set, the prompt-injection catalogue (`tests/fixtures/synthetic/mcp/injection_catalogue.json`), writes always through the gate, revision checks, undo, search caps, the AI bucket, `exclude_known`, incognito |
| `McpPipe.*`, `McpService.*`, `McpShim.*` | DACL, squatting (server and shim side), remote-path clients, line framing, non-shim clients, pairing binding, the signer rule, and an end-to-end run of the real `unrecorded-mcp.exe` against a test server (`UNRECORDED_MCP_DEV_SERVER_IMAGE`, dev builds only) |
| `ytm_ai_tests` | The consent/pairing UI through `AiBridge` (see QT_UI.md) |

**Manual end to end with a real client:** start a debug `Unrecorded.exe` with `YTM_DESKTOP_HOME` set to a temp folder whose `roaming\settings.json` is `{"ai":{"mcp_enabled":true}}`, then run `claude -p "<prompt>" --mcp-config <file> --strict-mcp-config --allowedTools mcp__unrecorded__get_queue ...` from a scratch folder, where the file names the shim with `env: {"YTM_DESKTOP_HOME": <same folder>}`. `--strict-mcp-config` keeps the user's own Claude settings out of it. Answer the pairing and consent dialogs in the window (or through UI Automation by accessible name).
## Live tests

- Run with `ctest --preset win-debug-live` and only when needed. All traffic goes through the engine `RateLimiter`.
- Mutating tests (like, playlist edits) must revert their change, even on failure (use a scope guard).
- **Opt-in (2026-11-28):** live tests reach the real profile only with `YTM_TESTS_USE_REAL_PROFILE=1`, which the `win-debug-live` preset sets. A `ctest -R` pattern that happens to match a `.live` test no longer reaches the account: without the variable `TestHomeGuard` gives it the temp home, so it fails or skips signed out.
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
| `HistoryBackfillLive.LIVE_ImportsTheAccountHistoryOnce` (5.9.6) | 1 (cap 3) | read only; imports into a scratch `listening.db` in `%TEMP%`, never the real one. 2026-11-26: 200 rows, one page (YTM sent no continuation) |
| `LiveParsers.LIVE_LargePlaylistFollowsThreeContinuations` (2.3.6) | 4 | read only; a public 4,805-track playlist, 3 continuation batches (the full walk is CollectionStore's and LibrarySync's) |
| `LiveParsers.LIVE_Album` / `LIVE_Artist` (2.3.7, 2.3.8) | 1 + 1 | read only |
| `LiveParsers.LIVE_SearchFilterAndSuggestions` (2.3.9) | 3 | read only |
| `LiveParsers.LIVE_WatchNextThenLyrics` (2.3.10, 2.3.11) | 2 | read only (lyric text is never printed) |
| `LiveParsers.LIVE_GetQueue` (2.3.12) | 1 | read only |
| `LiveAccounts.LIVE_ListsTheSessionsAccounts` (1.7.3) | 1 (cap 3) | read only: `getAccountSwitcherEndpoint` (falls back to `account/accounts_list`). Prints counts only (Google accounts, brand accounts, selected), never names or ids. Not run yet: no stored session on the dev machine on 2026-11-27 |
| `LiveAccounts.LIVE_SwitchToAnotherIdentityAndBackReadOnly` (1.7.3) | 4 (cap 7) | read only: the list, `account_menu` as the original identity, as another one, and back. Skips with a single identity; never mutates as another identity |
| `LiveMutations.LIVE_RateTrackLikeDislikeRemoveLike` (2.4.1) | 7 | `kJQP7kiw5Fk`: like, dislike, back to the original rating; skips if it was liked (re-liking would move it in Liked music) |
| `LiveMutations.LIVE_PrivatePlaylistCreateEditDelete` (2.4.2, 2.4.3) | 9 | a PRIVATE "Unrecorded test (safe to delete)" playlist: add 3, move, remove by `setVideoId`, delete |
| `LiveMutations.LIVE_AlbumLibraryAddRemove` (2.4.4) | 5 | album `MPREb_dcYZhAh5urI` saved and removed; skips if already saved |
| `LiveMutations.LIVE_SubscribeUnsubscribeArtist` (2.4.5) | 5 | artist `UCwZEU0wAwIyZb4x5G_KJp2w` subscribed and unsubscribed; skips if already subscribed |
| `LiveMutations.LIVE_RemoveOwnHistoryEntry` (2.4.6) | 6 | one reported play of `0125n60K-z8`, then that entry removed. Skips unless the whole history fits one page and the track is not in it, so it never removes a real entry |

Run the mutation tests one at a time (`ctest --preset win-debug-live -R LiveMutations.<name> -V`), and read the `[live]` lines: a `revert … FAILED` line means the account needs a manual fix. YTM applies a subscription and a history removal with a lag of seconds, which the tests wait for (3 s, and 5 s then 15 s).
- **Accounts fixture (1.7.3):** `tests/fixtures/synthetic/accounts_list.json` keeps the shape of the web client's account switcher (recon 2026-11-27) with synthetic names, handles, avatars and ids, plus hostile items (AuthUser 12, a `../../etc` page id, no index, control characters in a name, an http avatar, and since 1.7.4 an item with a valid index but invalid user ids, which is kept without an account key) that `AccountsList.*` and `AccountKey.*` expect to be dropped or cleaned. No raw capture was kept: the real answer lists names and emails.
- `LrclibProvider.LIVE_FindsAWellKnownSong` talks to lrclib.net (public, no account, at most two requests). Lyrics fixtures (`tests/fixtures/synthetic/lyrics_timed_android.json`, `lrclib_get.json`, `lrclib_search.json`) keep the real response shapes and timings with synthetic text: no copyrighted lyrics in the repo. Raw captures from `ytm-cli record-as` stay in `local/`.

## Jam client tests (Phase 10.6 to 10.8)

```mermaid
flowchart LR
    U["ytm_engine_tests<br/>Ed25519 (RFC 8032), JamProtocol (examples, hostile frames),<br/>ClockSync, SeqTracker, DriftController, JamFollower"] -->|fast suite| CT["ctest --preset win-debug"]
    I["ytm_jam_integration_tests<br/>(label jam)"] -->|"starts node src/main.ts<br/>port 0, per test"| S["real Jam server"]
    I -->|"2-3 JamClients + SimulatedJamPlayer"| S
    I --> CJ["ctest --preset win-debug-jam"]
    Q["ytm_app_tests / ytm_qml_tests<br/>JamBridge, tst_jam.qml"] --> CT
    D["ytm_drift_meter_tests<br/>synthetic delays, drift ramp, WAV"] --> CT
```

- **Unit tests** in the fast suite need nothing external:
  - **Ed25519:** the RFC 8032 §7.1 vectors, plus a Node-generated signature of the exact hello string.
  - **Protocol:** every `protocol/jam/examples` frame. Server frames must validate; `client-invalid.json` frames must fail the outbound check.
  - **Hostile frames:** oversize, too deep, unknown type, extra keys, and a 900 KB id that must fail fast.
  - **Sync logic:** ClockSync slewing, seq gaps, drift-controller convergence, and the follower driven with simulated time.
- **Integration tests:** `cd server\jam; npm ci --ignore-scripts` once, then `ctest --preset win-debug-jam` (9 tests, about a minute and a half). Each test starts its own server on an ephemeral port and skips if node or `node_modules` is missing. They cover:
  - create and join, chat, reactions, rate limits and roles;
  - three clients at ±3000 ppm staying under 80 ms across a transition (measured worst: 16 ms);
  - pause, seek and a late joiner;
  - kick, link rotation and host transfer;
  - a host crash and failover;
  - a 2 s drop at a transition;
  - a 2 s server freeze;
  - a region-blocked track;
  - a host that only sends pulses staying connected.
- **Headless participants:** `ytm-cli jam-client` (JAM_CLIENT_SYNC.md, 10.8.1).
- **Real audio drift:** `tools/drift-meter` (JAM_CLIENT_SYNC.md, 10.8.2), run by hand on two instances.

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

**Split suite** (11.1 to 11.5, 11.7.1): the FR and security suites run again against two gateways and two orchestrators on a real Redis, with WebSocket upgrades alternating between gateways so every room spans both, plus `test/split/` (Redis TLS against a TLS-only Redis that demands client certificates, with a fresh PKI from `deploy/make-tls.ts` (M11-26); key layout, write-ahead buffer and stale reads, reconstruction from a local copy and from a roll call, the gateway reaper, flags, draining, Postgres migrations, roles and the worker). Three edge-socket tests are skipped there because the in-test proxy distorts them (the edge code is the same in every role).

```powershell
cd server\jam
npm run test:split           # starts Redis, a TLS-only Redis (M11-26) and Postgres containers, runs, removes them (~2 min)
$env:JAM_TEST_REDIS='127.0.0.1:6390'; $env:JAM_TEST_REDIS_PASSWORD='...'; npm run test:split   # reuse a running Redis
```

`npm test` alone skips the Redis and Postgres tests (14 skipped). Results 2026-11-27 (after M10-46 and M11-26): `npm test` 117 tests, 103 pass / 14 skipped (the same on Node 26 in the image's test stage); `npm run test:split` 74 tests, 67 pass / 7 skipped.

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

## Unrecorded Connect tests (plan 10.10)

- **Server:** `server/jam/test/connect/connect.test.ts` (16): groups and presence events, the blind relay with server-stamped senders, handshake failures, pairing end to end, single-use and expiring codes, per-IP and server-wide brute-force limits, the pairing math (a substituted key changes the check code), removal and retirement, replacement and group caps, relay limits and frame caps, server identity with context `connect`, Origin rules, the phone remote's headers and file list, Connect switched off. Real sockets; boxes made with the remote's own `web/connect/connect-crypto.js`.
- **Engine unit:** `tests/engine/Connect/ConnectTests.cpp` (20, in `ytm_engine_tests`): X25519 (RFC 7748), HKDF (RFC 5869), vectors shared with the JS crypto, AAD binding, codes, the hello's domain separation, both pairing state machines including a relay in the middle, the replay guard, presence timeouts and the authority rule, handoff timing, presence and command encoding, server frame validation, the QR encoder against an independent decoder, the DPAPI group file, the simulated player.
- **End to end:** `tests/engine/Connect/ConnectIntegrationTests.cpp` (6, in `ytm_jam_integration_tests`, label `jam`): real `ConnectClient`s with silent players against the real Node server: pairing and names, a transfer's timing (target start vs sender fade asserted under 120 ms) with remote control and the authority passing back, a device starting while another plays (shows it, plays nothing), removal with rekey, a wrong code keeping the old group, a pinned server.
- **QML:** `tests/qml/tst_connect.qml` (6): the button and panel with no group, the device list with "Play here", the player bar in remote mode with a live position, the pairing code with a real QR and the check code, the full-screen player's button. Screenshots in `D:\ytm-builds\phase-10-connect\shots` when the folder exists.
- **Two processes by hand:** start the server (`node src/main.ts` with `JAM_PORT=0`, read the port from its `server.listening` line), then in two shells with different temp `YTM_DESKTOP_HOME`s: `ytm-cli connect-client --server http://127.0.0.1:<port> --name Desk --pair --approve --play dQw4w9WgXcQ` and, with the code it prints, `ytm-cli connect-client --server http://127.0.0.1:<port> --name Laptop --join <code> --transfer-to here --transfer-after 10`. Logs of a run: `D:\ytm-builds\phase-10-connect\shots\cli-e2e-*.log`.

## Platform seams and Windows-only suites (Phase 14.1, ADR-0251)

The engine's platform classes have one portable header and a `.cpp` per platform (`engine/PlatformSources.cmake`). Host-side tests for the seams:

- `PortableHeaders.PublicEngineHeadersHaveNoWindowsTypes` reads every header under `engine/Public` outside `Platform/Win` and fails on `wchar_t`, `std::wstring`, wide literals, `<windows.h>` and Win32 types (ADR-0265).
- `AndroidHost.*` and `NetworkMonitor.HostDrivenReportsOnlyChanges` drive the engine through `tests/engine/Api/FakeAndroidHost.h`, the in-memory `IAndroidHost` (its "Keystore" is a test double, not cryptography). Later Android ports (Keystore 14.1.2, CA roots 14.1.3) test against it. `NetworkPolicy.*` (the policy table, the conditions callback, the downloader hold, the engine on a metered network and under Data Saver) and `SleepTimer.*` (a fake clock: fade curve, pause, end of track, cancel) use it too; `tst_player.qml` and `tst_mobile_nowplaying.qml` cover the sleep timer's desktop and phone UI with no engine.
- `PathsRoots.*`, `SafeFsHandle.*`, `SecureMemory.*`: the portable APIs of Paths, SafeFs and SecureMemory, written so they also run on POSIX.

**Jam transport conformance** (14.1.7, ADR-0275): `JamTransportConformance/*` in `ytm_engine_tests` (fast suite, no label) runs the same tests against every `IJamTransport` built for the host: `WinHttp` and `Curl` on Windows, `Curl` elsewhere. `SetUpTestSuite` starts `tests/engine/Jam/ws-conformance-server.mjs` (Node built-ins only, no `npm ci`) on 127.0.0.1 with ephemeral ports. The server makes a throwaway ECDSA CA and leaf for 127.0.0.1 at start-up and hands the CA PEM and both SHA-256s to the tests over stdout; it exits when its stdin closes. The suite covers REST headers, bodies, status codes, redirects, the body cap and timeouts; the loopback-only rule for http/ws; WebSocket echo, fragments around a ping, automatic pongs, 1 MB messages, the 1009/1003/1005/1006 close codes, a client close code reaching the server, Abort from another thread, sends while receiving, back-pressure from a stalled server, a refused upgrade and a connect timeout; TLS refusal of an untrusted certificate and (curl only, since WinHTTP needs the CA in the Windows store) the leaf SHA-256 from `CURLINFO_CERTINFO`. Without `node` on PATH the suite skips. Keep both transports green when changing either one.

Android compile checks, both on the Windows desktop (docs/BUILD.md "Android compile check"): `tools/android/check-posix.cmake` (seconds, NDK only) and the `android-debug` preset's `ytm_engine` plus `tools/android/check-engine-link.ps1` (no undefined symbols).

**Android decoder fixture run (14.1.5).** `Mp4SampleReader.*`, `Mp4SampleReaderMalformed.*` and `Mp4SampleReaderFuzz.*` are portable and run on the desktop. The codec half runs on the emulator as a standalone program, `tests/android/AacDecoderDeviceCheck.cpp` (no gtest; its header has the NDK clang command line). It encodes a 4 s stereo sine (440 Hz left, 880 Hz right) with the platform AAC encoder, wraps the frames in a YouTube-shaped fMP4 with an edit list, and checks through `CreatePlatformDecoder`: 44.1 kHz stereo, the duration and the priming trim, both tones, the level, sample-accurate seeks against the straight decode, the end of the stream, and truncated or garbage input. Since 14.1.9 it is the ctest `android_aac_decoder_check` of the `android-x64-debug` build (it fails on any `FAIL ` line) and prints the decode speed (`INFO decoded … (N x real time)`). Run it on an emulator only, never on a phone.

**Windows-only suites** (they exercise a Windows implementation or Windows APIs directly; `tests/CMakeLists.txt` `YTM_TESTS_WINDOWS_ONLY` leaves them out of every non-Windows build): `SafeFsTests`, `FsNoThrowTests`, `PathsTests` (known folders), `ProcessHardeningTests`, `CrashReporterTests`, `SecretProtectorTests` (DPAPI, TPM), `LoginProfileTests`, `WebView2RuntimeTests`, `FallbackBackendTests` (the WebView2 host half), `JsSandboxTests` and `CipherSolverTests` (AppContainer child), `McpTransportTests`, `AssistantServiceTests` (DPAPI key store), plus the Jam integration tests (`ytm_jam_integration_tests`, label `jam`: `JamServerProcess` starts node as a child process). The Media Foundation decoder users (`DecoderTests`, `Mp4ValidatorTests`, `PlayerTests`, `RangeFetcherTests`, `VisualizerTapTests`, `CacheTests`, `StreamSourceTests`, `StreamResolverTests`) run on Android since 14.1.9 with the AMediaCodec decoder; their AAC tones come from the platform encoder there (`tests/engine/Audio/AndroidAacEncode.h`).

**Desktop-only suites** (`YTM_TESTS_DESKTOP_ONLY`): the modules Android compiles out (ADR-0262) take their tests with them: `MusicToolsTests`, `McpCoreTests`, `AssistantConsentTests` (both need the MCP session and music tools), `PkceLoopbackTests`, `SpotifyTests`, `MatcherPlannerTests`, `MigrationServiceTests`.

## Engine tests on the emulator (14.1.9)

The `android-x64-debug` preset builds `ytm_engine_tests`, `ytm_drift_meter_tests`, `ytm_search_bench_tests`, `ytm_aac_decoder_check` and `ytm-cli`. ctest runs each test on a running x86_64 emulator through `tools/android/adb-run.ps1` (the preset's `CMAKE_CROSSCOMPILING_EMULATOR`); the gtest lists are discovered on the emulator when ctest starts (`DISCOVERY_MODE PRE_TEST`), since the build machine can't run the binary. Emulators only: every script refuses a physical device, and `YTM_ANDROID_SERIAL` (or `-Serial`) must name an `emulator-NNNN`. The one exception is a dedicated test phone: set `YTM_ANDROID_TEST_DEVICE` to its exact serial (and `YTM_ANDROID_SERIAL` to the same) to run the arm64 build on it. Never set it for a personal phone.

```powershell
. .\tools\dev-shell-android.ps1
cmake --preset android-x64-debug
cmake --build --preset android-x64-debug
.\tools\android\emulator.ps1 start -Api 30            # or -Api 37
$env:YTM_ANDROID_SERIAL = 'emulator-5570'               # what emulator.ps1 printed
ctest --preset android-x64-debug -LE "live|jam" -j 3    # never without -LE "live|jam"
.\tools\android\jam-conformance.ps1 -BuildDir <the android-x64-debug build> -Serial emulator-5570
```

adb-run keeps a cache folder per binary on the device and pushes the binary, its libraries and its data again only when they change. The data sits next to the binary: `tests/fixtures`, `engine/` (the layout checks read the sources) and `protocol/jam`. The test sees them through relative `YTM_*_DIR` paths. With `-j 3` a full run takes about two hours, since each test costs a few seconds of adb round trips.

What differs from the desktop run:

- **Secret storage.** The POSIX `SecretProtector` fails closed until the Android Keystore host (ROADMAP 14.2.2), so the tests that store a protected key skip at run time with that reason: `YTM_SKIP_WITHOUT_SECRET_STORAGE()` from `tests/common/SecretStorage.h` (`CredentialStore.*`, the `AudioCacheManager` cache tests, `OfflineDownloader`, `AssistantKeys`, three `PlaybackController` cache tests, `EngineApi.AudioCacheInfoAndDownloadsSignedOut`, `JamIdentity.KeyFileIsCreated…`, `ConnectGroupStoreTests.RoundTrips…`). Drop the skip when 14.2.2 lands.
- **Real-time Player tests** skip on Android when the platform AAC decoder runs under 3x real time (measured once per process). The API 30 emulator's software decoder manages about 1.3x on a busy host, so they skip there; API 37 decodes at about 5.7x and runs them. A phone must never skip them.
- **AMediaCodec in a bare executable.** From API 37 (AIDL Codec2) the codec stalls after a few buffers unless the process runs a binder thread pool. `tests/common/AndroidBinderThreadPool.cpp` starts one at load time in every test executable and in `ytm-cli` (the app process has one already).
- **Jam conformance.** The test process can't start node on the device, so `tools/android/jam-conformance.ps1` starts `ws-conformance-server.mjs` on the host, forwards its plain and TLS ports with `adb reverse` (127.0.0.1 on both sides, so the loopback-only rule for plain ws still holds), pushes the server's first line and names it in `YTM_JAM_CONFORMANCE_SERVER`. A plain `ctest` run reports the 24 `Curl` tests as skipped (no node). The Jam integration tests (`ytm_jam_integration_tests`) stay Windows-only.
- **ytm-cli** runs offline: `android_cli_version`, `android_cli_paths` and `android_cli_scrub` (a recorded fixture through the scrubber into the run's scratch home, `@HOME@`).
- **Crypto known-answer vectors** (`CryptoVectors.*`, `ConnectCrypto.*`) run unchanged against the OpenSSL backend; so do the 4 GiB refusals, which found a missing size check in the POSIX AES-GCM and HMAC (fixed: they refuse inputs over 4 GiB like Windows).
- The search benchmark has an optimised twin, `Optimised.SearchEngine.FiftyThousandTracksUnderBudget` (`ytm_search_bench_tests`, -O2 NDEBUG), for the PERFORMANCE.md number. The emulator is not the reference phone.
- **The JS sandbox** (14.1.6, ADR-0339). `JsSandboxTests` and `CipherSolverTests` stay Windows-only in ctest: a bare executable can't bind the isolated `JsBoxService`. Their Android counterparts run inside the app, in the debug-only `HostSelfTest` instrumentation, against the real service: run `tools\android\host-selftest.ps1 -Serial <emulator> -Apk <debug apk> -PlayerFixture local\fixtures\base_<id>.js` once per image (API 30 and 37). It checks the box's isolation through `Inspect()` (isolated UID, `Seccomp: 2` with our own filter, `socket()` fails with `EPERM`, no access to the app's data), the limits and deadline, the host timeout and rebind, the idle unbind, the watchdog, and the recorded player's signature and n outputs (pushed for the run and removed after; without `-PlayerFixture` those checks are skipped with a note). No live YouTube traffic.

## Sign-in and fallback WebView tests on the emulator (14.4, ADR-0348)

`selftest.WebSelfTest` (debug APK only) drives the real `LoginActivity`, `FallbackPlayer` and `WebProfile` through the engine's own entry points (`RunInteractiveLogin`, `DeleteLoginProfile`, `WebViewFallbackDriver`). It never loads Google: a debug-only responder answers accounts.google.com and music.youtube.com with made-up pages from `app/android/package/debug/assets/selftest/` after the real allowlists have accepted the request, and the WebView's proxy points at 127.0.0.1:9, so anything else fails on the device. No test signs in.

```powershell
. .\tools\dev-shell-android.ps1
.\tools\android\login-selftest.ps1 -Serial emulator-5572 -Apk <android-x64-debug>\app\android\android-build\build\outputs\apk\debug\android-build-debug.apk
```

The script takes the shared emulator lock (`C:\wt\emu-locks\<serial>`, waits while another run holds it), installs the APK, runs the instrumentation, saves the report and logcat to `-Out`, and fails on any `FAIL` line, a missing `RESULT ok`, or a made-up session value (`selftest-fake-…`) anywhere in logcat. What it checks: the guard (an activity with no sign-in waiting closes and loads nothing), Cancel, add-account mode, sign-out during sign-in, the WebView settings, `FLAG_SECURE`, filtered touches, no JS bridge in the page, hostile links and http blocked, the session through JNI into `CredentialStore` and back, the cookies.txt picker (a wrong file first, then a right one; no persisted URI permission), the fallback bridge (origin and main-frame gate, the desktop parser dropping a malformed message, play, position, duration, seek, cubic volume, an ad, navigation off music.youtube.com refused, background pauses, Play refused in the background, nothing resumes by itself), the wipe (the scan finds the made-up session in the profile's files before, nowhere after, and the cookie database is gone) and a sign-in after the wipe.

Results on 2027-01-01: **API 37** (WebView 145) 60 checks pass; **API 30** (WebView 83) 35 pass: that WebView has no document-start scripts, so the fallback refuses with `WebViewOutdated` (checked) and the bridge checks don't run there. The API 30 image has no Play Store to update its WebView; real API 30 phones get updates.

`selftest.LoginSpike` is not a test: it is the 14.4.0 spike a person runs with `tools/android/login-spike.ps1` (AUTH.md).

## Phone UI on the emulator (14.2.6, 14.5.7)

No phone is ever used: every check of the phone UI's system calls runs on the API 30 and API 37 emulators. `tools/android/ui-check.ps1` drives the debug APK through logcat (tags `ytm.ui`, `ytm.uicheck`, `ytm.host`), `dumpsys`, uiautomator and screenshots. Airplane mode is on for the whole run, and the script reads every setting it changes first and puts it back in `finally` (font scale, animator scale, night mode, the cutout overlay, the system palette, the navigation mode, airplane mode, stay-awake).

```mermaid
flowchart LR
    S[ui-check.ps1] -->|settings / cmd overlay / uimode| E[Emulator]
    S -->|am instrument -e actions| U[UiCheck instrumentation<br/>debug APK only]
    U -->|nativeRun| M[MobilePlatform<br/>GUI thread]
    M -->|JNI| A[AndroidUi.kt]
    A -->|logcat ytm.ui| S
    E -->|onConfigurationChanged| A
```

```powershell
.\tools\android\ui-check.ps1 -Serial emulator-5570 -Apk <apk> [-Out build\ui-check]   # then -Serial emulator-5572
# -> build\ui-check\<serial>\ui-check.txt (PASS/FAIL lines, RESULT), logcat.txt, screenshots
```

- **Start:** a cold start after `pm clear` logs `splash: released` (Qt's first frame), MobilePlatform's first `native state:` line, then `engine: created` (the engine after the window, ADR-0210); the screenshot shows the first run.
- **System state:** font scale 2.0, animator scale 0 and 0.5, dark and light mode, and the tall cutout overlay must each change the `native state:` line (`font=`, `animator=`/`animations=`, `dark=`, `insets=`). On API 31+ a new `theme_customization_overlay_packages` palette must change `accent500=` and show `dynamicColour=1 systemTheme=1`; on API 30 both stay 0.
- **Calls:** `UiCheck` (`app/android/package/debug/src/.../selftest/UiCheck.kt`, not in release builds) runs a closed list of actions through `MobilePlatform` on the GUI thread (`MobilePlatformAndroid.cpp`, `RunUiCheck`): haptics (each kind's constant and `performed=true` in the log; an unknown kind is refused), keep-screen-on (`FLAG_KEEP_SCREEN_ON` in `dumpsys window`, set and cleared), the obscured-touch filter, the share sheet for text and for a PNG through the FileProvider (the chooser on top, the file staged under a random name), refused shares (HTML, a remote URL), the document picker (a file in Downloads picked in DocumentsUI by uiautomator and copied to `cache/picked/`), the battery list and the notification permission or settings, the signing certificate, and leaving with `moveTaskToBack`.
- **Predictive back (API 34+):** with gesture navigation, a short edge swipe that comes back logs `back: started` and `back: cancelled`; a long one logs `back: invoked`.

What an emulator can't show: how a haptic feels (the call and the View's answer are checked, not the motor), and the colours a real wallpaper on a given phone would give (the palette path is checked with the system's own palette overlay).

## Download and offline checks on the emulator (14.7)

`tools/android/downloads-check.ps1` clears the app's data on one emulator and runs real downloads from a slow local source (`-a <package>.action.DEBUG_DOWNLOADS`, debug builds only, ADR-0357). Nothing reaches YouTube. Take the emulator's lock first.

```powershell
. .\tools\dev-shell-android.ps1
.\tools\android\downloads-check.ps1 -Serial emulator-5572 -Apk <debug apk> -Out D:\<build>\downloads   # then -Serial emulator-5570
```

```mermaid
flowchart LR
    Q["Queue 3 tracks"] --> J["Job (API 34+) or<br/>dataSync service"] --> A["Airplane mode<br/>on, off"] --> M["Metered Wi-Fi<br/>on, off"] --> K["Kill the process,<br/>start again"] --> C["Cancel in the<br/>notification"] --> O["Airplane mode:<br/>browse and play"]
```

A resume is proven by the offsets the source logs (`download source <id> read <n> at <offset>`): the first read after an interruption must be at 262144 or later. The airplane-mode part starts a new process, finds the banner, Library and the song through the accessibility tree, taps them, and expects the media session to play and the mini player to name the song and its artist. Back online, the banner must go: that proves engine events reach the UI library. The third track is slow on purpose, so Cancel can be tapped in the shade. A run takes about 4 minutes, more on a busy PC (the device encodes the three tones first). On API 37 the emulator's GLES renderer draws striped fills; they aren't ours. Settings it changes (airplane mode, the metered flag) are put back at the end.

## Playback service checks on the emulator (14.3)

`tools/android/playback-check.ps1` installs a debug APK and checks the media session, notification, focus, buttons, locks and resumption on one emulator, with the offline fixture tracks only (ADR-0334: nothing reaches YouTube). Take the emulator's lock first (`C:\wt\emu-locks\<serial>` when several agents share the emulators). It writes a PASS/FAIL report, the `dumpsys` output and logcat to `-Out`:

```powershell
. .\tools\dev-shell-android.ps1
.\tools\android\playback-check.ps1 -Serial emulator-5572 -Apk <android-build>\build\outputs\apk\debug\android-build-debug.apk -Out D:\<build>\playback
.\tools\android\playback-check.ps1 -Serial emulator-5572 -Out D:\<build>\playback-fgs -FgsTimeout   # adds the 10 min 30 s pause
```

What stands in for hardware: `cmd media_session dispatch` (API 31+) and `input keyevent` (also for play, pause, next and previous on API 30, where the dispatch command crashes Media3 1.11.2, ADR-0333) for headset and Bluetooth buttons; `selftest.SessionProbe` (`am instrument`) as a Media3 controller; `selftest.FocusProbe` (a debug receiver in its own process) as another app taking focus; `AUDIO_BECOMING_NOISY` sent under `adb root` (a protected broadcast) for unplugged headphones; `KEYCODE_SLEEP` and `dumpsys deviceidle force-idle` for screen off and Doze. The list of what can't be emulated is in PLATFORM_ANDROID.md, "Media session".

**Jam with the screen off (14.3.6).** The emulator joins as a guest; the host is `ytm-cli jam-client` on the PC (a simulated player), both on a local `server/jam` (`npm ci --omit=dev`, `JAM_HOST=127.0.0.1`, a fixed `JAM_PORT`) reached from the emulator with `adb reverse`. The host queues the fixture ids (`--add ytmFixture1:45`), the guest joins with `am start -n com.unsignedhub.unrecorded/.MainActivity -a com.unsignedhub.unrecorded.action.DEBUG_JAM --es server http://127.0.0.1:<port> --es token <link>` and logs `status … sync=… drift=…` every 10 s under the tag `ytm.jam`. Then `KEYCODE_SLEEP`, and the drift log is read afterwards.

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

## Clean-VM install test (Exit M9)

```mermaid
sequenceDiagram
    participant H as Host: tools\sandbox\m9-clean-vm.ps1
    participant S as Windows Sandbox (fresh Windows)
    participant U as User
    H->>S: m9.wsb maps out\ (read-only) and local\m9-sandbox (results)
    S->>S: inside-sandbox.ps1: SHA256 check, silent per-user install, shortcut, launch, first-frame log
    U->>S: sign in, play a track
    U->>S: double-click "M9 - uninstall check"
    S->>H: install.txt, uninstall.txt, setup.log, ytm-first-run.log
```

1. Once, elevated: `Enable-WindowsOptionalFeature -Online -FeatureName Containers-DisposableClientVM -All`, then restart.
2. `tools\package.ps1` (builds `out\Unrecorded-<v>-setup.exe` and `SHA256SUMS`).
3. `tools\sandbox\m9-clean-vm.ps1`. The sandbox installs and launches the app by itself; sign in and play there, then run the desktop shortcut for the uninstall check. Results are in `local\m9-sandbox\` (gitignored). Clipboard redirection is off so nothing from the sandbox session reaches the host.
## Local CI/CD (0.6.2)

The project no longer runs on GitHub, so CI runs on this machine. It isn't tied to one version control system.

```mermaid
flowchart LR
    G["git HEAD<br/>(local history)"] --> A
    D["Diversion commit id<br/>(active VCS)"] --> A
    H["git post-commit hook<br/>(optional, main copy only)"] --> R
    A["tools/ci/ci-agent.ps1<br/>watches every 60 s"] --> R["tools/ci/run-ci.ps1"]
    R --> C["checkout<br/>detached worktree local/ci/work"] --> Y["hygiene<br/>secrets, account data, bytecode,<br/>findings.json, duplicate ADRs"]
    Y --> F["configure"] --> B["build<br/>engine + CLI + app + tests"] --> T["test<br/>ctest (no live tests)"]
    T -. "-Package" .-> P["package (CD)<br/>Release, dist checks, installer"]
    T & P --> O["local/ci/runs/&lt;time&gt;-&lt;sha&gt;/<br/>step logs, result.json, artifacts"]
    O --> DB["dev board: Local CI line"]
```

- **Run once:** `tools\ci\run-ci.ps1` (HEAD; `-Ref <branch>`, `-Clean` for a from-scratch build, `-Package` to also build the installer as an artifact). The artifacts are `SHA256SUMS` and exactly the files it lists, each re-hashed against it (an `artifacts` step after `package`).
- **Runner:** `tools\ci\ci-agent.ps1` watches git HEAD and the Diversion commit id and runs the pipeline when either moves (`-Once` for a single check, `-Package` for CD). Optionally `tools\ci\install-hook.ps1` adds a git post-commit trigger (main working copy only, so agent worktrees don't queue builds). It installs where git runs hooks (`git rev-parse --git-path hooks`, so `core.hooksPath` is honoured) and never overwrites or removes a `post-commit` hook it didn't write.
- **Isolation:** the pipeline builds a detached worktree at the commit, never your working copy; one run at a time (a lock file); `YTM_DESKTOP_HOME` points at `local/ci/home`.
- **Account-data check:** set `YTM_CI_ACCOUNT_NAMES` (semicolon-separated) to names that must never appear in `tests/fixtures`; the names stay in your environment, never in the repo.
- **First run (2026-11-27):** checkout 1 s, hygiene 2 s, configure 90 s, build 208 s, test 73 s, 354/354 green. Incremental runs take about 2 minutes.
- `.github/workflows/ci.yml` and `release.yml` stay in the tree for the day the project returns to GitHub; nothing runs them now.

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
