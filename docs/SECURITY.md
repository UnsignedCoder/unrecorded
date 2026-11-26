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
| Google session cookies (`cookies.bin`) | Other local users, offline disk theft, logs, crash dumps. **Not fully defendable:** infostealers running as the same user can call DPAPI themselves (as Discord token stealers do, and Chrome's App-Bound Encryption was bypassed within weeks) | DPAPI (user-bound) defeats other users and offline theft only. Never logged (linear redactor), never passed to UI/skins, excluded from diagnostic bundles. Planned: keep cookies in memory, decrypt only when needed, offer "sign out everywhere" guidance, and investigate DPAPI-NG/TPM-backed protection (Phase 1). Honest stance: a compromised user account means a compromised session |
| Session cookies sent on stats pings (4.9) | A tampered `/player` response steering cookie-bearing pings elsewhere | `IsAllowedStatsUrl`: exact https prefixes on three YouTube hosts under `/api/stats/`, no userinfo, backslash, whitespace or CR/LF; nothing sent when signed out |
| Encrypted audio cache | Casual extraction/redistribution | AES-256-GCM, DPAPI-protected key (intent barrier, see DISCLAIMER) |
| Engine process | Malicious media files / player JS / BotGuard JS | Up-to-date FFmpeg with a minimal component set; QuickJS with memory/time limits and no host I/O bindings |
| Fallback WebView2 | Navigation to attacker pages, script bridge abuse, a compromised page driving the engine | **Implemented (3.8):** top-level navigation limited to 3 hosts; every request filtered (`WebResourceRequested`, all contexts) to a Google/YouTube allowlist with userinfo/backslash/suffix tricks rejected; inbound messages only from the `https://music.youtube.com/` source, validated against an exact six-key shape (`ParsePageMessage`, 4 KB, depth 2); a fixed outbound command set; popups, downloads, permissions, dialogs, DevTools and host objects off; hosts-only logging. Worst case for a hostile page: false state or position reports, never code or file access in the engine |
| User skins/themes | Code execution, data exfiltration | **Implemented (6.6/6.7):** themes are data: allowlisted tokens, re-serialised before storage, slug file names, 64 KB cap. Skins are code: per-skin explicit trust before anything runs, only allowlisted slots from the skin's own folder, QML has no network at all (`OfflineQmlNetworkFactory`, tested and live-verified) and no file APIs. Residual: a trusted skin can use bridge commands and `Qt.openUrlExternally` (documented in the consent text) |
| Updates | Hijacked update channel | HTTPS GitHub Releases + signature/hash verification (Phase 9) |
| Jam server | Spoofed host actions, spam, DoS, room enumeration | Server-side authority checks, 128-bit join tokens, token-bucket limits, schema validation |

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

**Open (could not verify):** Qt git-tag signing, WER LocalDumps configuration on dev machines, `QT_QML_DEBUG` absence in release builds (check at packaging).

## M6 security pass (2026-11-26)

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
