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
