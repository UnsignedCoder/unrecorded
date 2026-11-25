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
3. **Fix or mitigate** every finding before merging, and record it below.

## Threat model (living)

| Asset | Threat | Current/planned control |
|---|---|---|
| Google session cookies (`cookies.bin`) | Infostealers, other local users, logs, crash dumps | DPAPI (user-bound), never logged (Logger redaction), never passed to UI/skins, excluded from diagnostic bundles |
| Encrypted audio cache | Casual extraction/redistribution | AES-256-GCM, DPAPI-protected key (intent barrier, see DISCLAIMER) |
| Engine process | Malicious media files / player JS / BotGuard JS | Up-to-date FFmpeg with a minimal component set; QuickJS with memory/time limits and no host I/O bindings |
| Fallback WebView2 | Navigation to attacker pages, script bridge abuse | Strict host allowlist, request filtering, bridge accepts only the expected message schema from the music.youtube.com origin |
| User skins/themes | Code execution, data exfiltration | Themes: allowlisted tokens only. Skins: install warning, network access blocked, no file APIs exposed |
| Updates | Hijacked update channel | HTTPS GitHub Releases + signature/hash verification (Phase 9) |
| Jam server | Spoofed host actions, spam, DoS, room enumeration | Server-side authority checks, 128-bit join tokens, token-bucket limits, schema validation |

## Milestone log

_No milestones completed yet. Add a `### M<N> (<date>)` section for each pass, covering: scope reviewed, findings, exploit techniques researched, and fixes._
