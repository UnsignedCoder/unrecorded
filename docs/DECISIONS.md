# Architecture Decision Records

> **When to read this:** before reversing or working around a design choice. Each ADR has the context, the decision and its consequences. Append new ADRs; never rewrite old ones (supersede them instead).

### ADR-0001: Replace Electron with a purpose-built YouTube Music engine (2026-11-25)
**Context:** the original design embedded a hidden Chromium (Electron BrowserView) running music.youtube.com, plus a second Chromium for the UI. That's heavy (two Chromium instances, 200MB+) and built from general-purpose browser tooling.
**Decision:** a native C++23 engine that speaks only YouTube Music. InnerTube API with the user's Premium cookies, own stream resolution (QuickJS limited to YouTube's cipher/n-param/PoToken snippets), FFmpeg decode and miniaudio/WASAPI output.
**Consequences:** far lower RAM/CPU and full control of buffering and playback rate (The Jam needs this). In exchange, stream resolution can break when YouTube changes anti-bot measures. That risk is isolated in `engine/*/Stream` and covered by ADR-0002.

### ADR-0002: Emergency WebView2 fallback player (2026-11-25)
**Decision:** a minimal hidden WebView2 locked to music.youtube.com (strict navigation and request allowlist) behind `IPlaybackBackend`. Used only when native resolution fails (SABR-only, canary failure) or for non-Premium accounts (so ads still play, see ADR-0008). The same component hosts the one-time Google login window.
**Consequences:** the app keeps working through YouTube changes. In fallback mode The Jam can only hard-seek (no rate control).

### ADR-0003: Drop the Python/ytmusicapi layer (2026-11-25)
**Decision:** metadata comes from the engine's own InnerTube client, normalised to the original `metadata.json` schema.
**Consequences:** no Python runtime to ship, one login instead of separate OAuth, and parsers we own (with fixture tests and `LogParserDrift`).

### ADR-0004: Qt 6 Quick/QML for the main UI (2026-11-25)
**Decision:** Qt Quick, with user customisation in two tiers: `theme.json` tokens (allowlisted) and full QML skin folders (hot reload, network blocked).
**Consequences:** one native process, GPU rendering, and deeper customisation than CSS. Qt is LGPL, so it must be linked dynamically.

### ADR-0005: TypeScript/CSS web UI on branch `ui/web` (2026-11-25)
**Decision:** a separate long-lived branch where the collaborator builds a TS/CSS UI in a WebView2 shell against the same `EngineApi`. Only the shell and bridge are scaffolded for them.
**Consequences:** `engine/` must stay Qt-free, and the engine API is versioned.

### ADR-0006: Windows first (2026-11-25)
**Decision:** ship on Windows. Platform-specific code goes behind interfaces so macOS/Linux ports are possible later (Qt, FFmpeg, miniaudio, curl and QuickJS are all portable).

### ADR-0007: PascalCase members instead of `m_` (2026-11-25)
**Context:** the original Logger used `m_logFile`. The author's broader C++ style (used across their game projects) is PascalCase members with `b`-prefixed bools and no `m_`.
**Decision:** follow the broader style everywhere. The Logger was migrated in its upgrade.

### ADR-0008: Native engine only for Premium accounts (2026-11-25)
**Context:** the native engine never plays ads. The original design promised the app "does not strip advertisements".
**Decision:** non-Premium accounts use the fallback backend, which runs YouTube's own ad-supported playback.

### ADR-0010: Dependency pins from the 2026-11-25 audit (2026-11-25)
**Decision:**
- Qt **6.12.1** LTS (6.8 open-source LTS has ended).
- vcpkg pinned to a reviewed `master` commit (the 2026.10.16 baseline ships zlib 1.3.2 with CVE-2026-85091). Target versions: zlib 1.4, brotli 1.2.1, nghttp2 1.71.0, curl 8.23.0, FFmpeg ≥ 9.0.
- **quickjs-ng v0.18.0 vendored at an exact commit and run out of process** (sandboxed low-integrity/AppContainer helper with job-object memory/CPU limits; no bytecode loading, no std/os modules), because upstream no longer issues CVEs.
- Minimal hardened builds: curl HTTP-only with no NTLM/Negotiate/Digest/proxy auth; FFmpeg `--disable-everything` plus only the matroska/mov demuxers and opus/aac decoders; miniaudio with `MA_NO_DECODING`/`MA_NO_ENCODING`, WASAPI only.
- QtNetwork is never used for untrusted traffic; the engine's curl client is.
**Consequences:** Phase 3's JsRuntime becomes an IPC helper process (`ytm-jsbox.exe`) instead of in-process. Full details are in `docs/DEPENDENCIES.md`.

### ADR-0015: Chunked AES-256-GCM cache format (`.ytmc` v1) + encrypted inventory (2026-11-26)
**Context:** the plan said `[12B nonce][ciphertext][16B tag]` per file. That isn't random-access: a seek would need the whole file decrypted (plaintext in memory) or written somewhere (forbidden).
**Decision:** 64 KiB plaintext chunks, each sealed separately. Nonce = per-file random 8-byte prefix + chunk index. AAD = header + index + is-last flag, which blocks reorder, cross-file transplant and truncation. A file-size check blocks extension. Key: random 256-bit, DPAPI-protected (`cache_key.bin`). The inventory (video ids, play times, pins) is itself AES-GCM sealed (`inventory.bin`), so the cache reveals nothing about listening history. All crypto goes through CNG.
**Consequences:** seeks decrypt only the chunks they touch, with the same intent-barrier stance as before (DISCLAIMER). Verified by the NIST vector plus tamper/truncation/extension/swap/transplant tests.

### ADR-0014: Decode with Windows Media Foundation (AAC), not FFmpeg (2026-11-26)
**Context:** the plan called for a minimal FFmpeg build (WebM/Opus + MP4/AAC). FFmpeg is the largest third-party C attack surface in the design (2026 demuxer CVEs in the components we'd use), and vcpkg's port can't select individual demuxers or decoders. YouTube Music serves **AAC in MP4 to every client** (itag 140 at 128k; **itag 141 at 256k for Premium**), and Media Foundation decodes that natively on every supported Windows, patched by Windows Update.
**Decision:** Phase 4 decodes MP4/AAC with Media Foundation (`IMFSourceReader` over our own `IMFByteStream`, which wraps the range fetcher or the encrypted cache). FormatSelector prefers 141, then 140. Opus/WebM (251/774) is not used. FFmpeg is dropped from the dependency plan. miniaudio stays for output (WASAPI, device changes), with `MA_NO_DECODING`/`MA_NO_ENCODING`.
**Consequences:** no third-party decoder. Same top quality for Premium (256k AAC). Windows-only decode path, which macOS/Linux ports replace with AudioToolbox/GStreamer behind the same `IAudioDecoder` interface. Re-check if YouTube ever stops serving AAC.

### ADR-0011: SQLite for listening history, plaintext at rest (2026-11-26)
**Context:** listening history needs indexed time-range queries, durability through crashes, and migrations. The MCP plan audit (M7, M9) required explicit build hardening and an at-rest decision.
**Decision:** a pinned SQLite amalgamation (SHA3-verified) with hardened compile flags (`DQS=0`, no load_extension, `TRUSTED_SCHEMA=0`, …) and `DBCONFIG_DEFENSIVE`. One writer thread, WAL. **Plaintext at rest** under the user-profile ACL, the same posture as browser history. Excluded from diagnostic bundles and dumps. BitLocker guidance. SQLCipher reconsidered on user demand.
**Consequences:** fast local stats. A same-user attacker can read history, which is documented in SECURITY.md.

### ADR-0012: Own MCP / JSON-RPC implementation, no sampling or elicitation (2026-11-26)
**Decision:** implement MCP ourselves (small surface, auditable, reuses `ParseJson` + valijson, fuzzed, golden conformance transcripts) instead of a third-party SDK. Pin one spec revision. Do not declare sampling, elicitation or roots: sampling amplifies prompt injection, and consent must only ever happen in our own UI.

### ADR-0013: MCP transport is a named pipe + stdio shim, no TCP (2026-11-26)
**Decision:** no localhost HTTP listener, which avoids DNS-rebinding and browser-CSRF classes. The pipe is created with `FIRST_PIPE_INSTANCE`, an owner-only DACL and `PIPE_REJECT_REMOTE_CLIENTS`; squatting raises an alert. The shim verifies the server process and signer. Clients are paired per client and revocable; identity comes from the verified parent process, not the self-reported `clientInfo`.
**Consequences:** works with every stdio MCP client. Same-user malware remains out of scope to fully prevent (documented).

### ADR-0009: Dependency security gate and milestone security pass (2026-11-25)
**Decision:** every dependency is CVE-checked and provenance-verified before install (we write our own when in doubt), and every milestone gets a security review plus research into real-world exploits of comparable software. See `docs/DEPENDENCIES.md` and `docs/SECURITY.md`.

### ADR-0015a: QuickJS sandbox limits are measured, not guessed (2026-11-26)
**Context:** the first limits (128 MB JS heap, 1 MB JS stack, default 1 MB native stack) were picked before running the real workload. Preprocessing a real 2.7 MB `base.js` crashed the box (native stack overflow) and then ran out of heap (QuickJS reports OOM as a thrown `null`).
**Decision:** a 32 MB native stack (`/STACK`) with the QuickJS stack check at 16 MB, a 384 MB JS heap and a 512 MB job cap. The measured peak is 176 MB. The box always links the **release** `qjs.lib`, even in Debug builds: debug QuickJS took more than 30 s where release takes 5.6 s.
**Consequences:** the job cap still bounds a malicious script to 512 MB per box, and the box is killed and respawned on any breach.

### ADR-0016: Solve sig / n challenges with the vendored yt-dlp-ejs solver, inside the sandbox (2026-11-26)
**Context:** the 3.0 spike showed every audio URL arrives as `signatureCipher`, and YouTube's n-parameter throttling applies too. Regex extraction of the transform functions (plan 3.2.3) breaks on every player refactor. yt-dlp moved to an AST-based solver (`yt-dlp/ejs`) for exactly this reason.
**Decision:** vendor **yt-dlp-ejs 0.8.0** (Unlicense; bundles meriyah 6.1.4 ISC and astring MIT) in `third_party/yt-dlp-ejs/0.8.0/`:
- Provenance: the PyPI wheel SHA-256 matches, and PyPI attests it was built by GitHub Actions `yt-dlp/ejs` `release.yml`.
- Review: `core.min.js` read in full; `lib.min.js` scanned for host or network APIs.
- Runtime: `CipherSolver` checks both files' SHA-256 before loading, and runs them **only inside ytm-jsbox** (ADR-0010). It never runs in the engine process.
- Caching: a preprocessed player is cached per player id (in the sandbox and on disk), so each track costs one small solve call (about 0.3 s).

This replaces the regex plan for 3.2.3 and 3.2.4.
**Consequences:**
- A player change that breaks the solver is fixed by re-vendoring a newer ejs release (new folder, new hashes, new review), not by editing our own regexes.
- Third-party solver code runs, but only behind the low-integrity, job-confined, host-API-free boundary.
- The solver's output is parsed as untrusted JSON.

### ADR-0017: Signed-out streams are cut off after ~1 minute; the native engine stays Premium-only (2026-11-26)
**Context:** the first signed-out spike fetched the first 64 KB of two tracks and concluded that no PoToken was needed. Playing a whole track through `ytm-cli play` showed that conclusion was wrong. A probe across offsets (`LIVE_SPIKE_RangeReachabilityWithoutPoToken`) found that googlevideo serves only about the **first 65 to 80 seconds** of audio (around 1 to 1.3 MB of itag 140) and returns HTTP 403 for every later range, even after a fresh resolve. Enforcement is **bucketed per resolve**: some resolves (URLs with a different `fexp`) serve the whole file. `ANDROID_VR`, listed publicly (yt-dlp PO Token Guide, edited 2026-07-12) as needing no GVS PoToken, was cut off at the same point here. Sending the client's own User-Agent made no difference. The same guide states that **YouTube Premium subscribers need no GVS PoToken on any client.**
**Decision:**
- The native path stays **Premium-only**, as already planned (1.7.2). Signed-out and free users get the fallback player. Full signed-out native playback would need BotGuard PoToken minting (3.3), which stays deferred until the Premium spike shows it is needed.
- Client-strategy chain (3.1.1): signed in, `WEB_REMIX` only, since it carries the account and the account must never go through a client that doesn't use it. Signed out, `WEB_REMIX` then `ANDROID_VR` (backstop for SABR-only or unplayable answers). `ClientProfile.bSupportsCookies = false` means the session is never sent.
- The stream canary (3.7) probes a range three quarters into the file as well as the head, so an early cut-off can't pass as healthy again.
**Consequences:**
- Signed-out LIVE tests only exercise the first minute (the play test seeks to 40 s).
- `ytm-cli play` warns when signed out.
- Media Foundation reads the end of the file while opening, so a signed-out stream can fail to open altogether when the cut-off lands before the tail.

### ADR-0018: Engine API v1 is a facade with completion callbacks (2026-11-26)
**Context:** two UIs (Qt on `main`, TypeScript on `ui/web`) must drive one engine with no Qt types, and the web side talks JSON-RPC.
**Decision:** a single `Engine` facade (`engine/Public/Api/EngineApi.h`). Async commands take a `Completion<T>` called on a worker thread. Ongoing state is typed events on `EventBus` (`Events.h`). Playback goes through the non-blocking `PlaybackController`, and the queue is the thread-safe `QueueModel`. Versioning is an integer `EngineApiVersion` (1).
**Consequences:** a JSON-RPC request maps directly to a completion, and an event to a notification. The Qt bridge must queue every callback and event to the GUI thread. No secret (cookies, tokens, stream URLs) is reachable through the facade.

### ADR-0019: Own SVG icon set and the system UI font instead of bundled Material Symbols + Inter (2026-11-26)
**Context:** the plan (6.4.3) called for Material Symbols and a bundled Inter font. Both are font binaries parsed by the OS font engine. Font parsers are a recurring exploitation target (FreeType CVE-2025-27363 was exploited in the wild), every bundled binary falls under the dependency gate, and the icon font alone is several MB for the ~40 glyphs we use.
**Decision:**
- **Icons:** our own 24×24 SVG set (`app/qml/design/icons/`, 42 glyphs), generated by `tools/icons/make_icons.py`, which also XML-validates every file. The glyphs are white and recoloured by `Icon.qml` (MultiEffect colorization), so they're crisp at any DPI, original (no YouTube or Google assets) and replaceable by skins.
- **Font:** the theme token `fontFamily`, defaulting to Windows 11's **Segoe UI Variable** (Segoe UI on Windows 10). Nothing is bundled. Themes may name any installed font, but never a file (THEMING_AND_SKINS rules).
**Consequences:** no new dependency and no font binaries to audit. Inter can still be added later through the gate if a cross-platform build needs a consistent font.

### ADR-0010b: The JS sandbox is a capability-less AppContainer with process mitigations (2026-11-26, M6 security pass)
**Context:** the M6 review found ADR-0010's "low-integrity/AppContainer" was only low integrity in code. Low integrity blocks *writes up*, but an escaped script could still read `cookies.bin`, call DPAPI as the user and open sockets: full account takeover after one QuickJS memory bug.
**Decision:** `ytm-jsbox` runs in an AppContainer (`unsignedhx.unrecorded.jsbox`) with **zero capabilities** (no network, no user-profile access, implicitly low integrity), launched `DETACHED_PROCESS` with mitigations: Microsoft-signed DLLs only, no remote/low-label image loads, extension points disabled, strict handle checks, **no child processes** (a console app with `CREATE_NO_WINDOW` still spawns conhost.exe, which that policy blocks: exit 0xC0000142, hence detached), plus a 300 s per-process CPU limit in the job. The exe ACL grants ALL APPLICATION PACKAGES read/execute (Program Files already does). Fail closed: no AppContainer means no native resolution, so the fallback player plays. `JsSandbox::Inspect()` reads the real token/mitigations and a test asserts them.
**Consequences:** a sandbox escape now yields code in a process that can't reach the network or the user's files. Replies are parsed as hostile (type-checked; every requested challenge must be answered; a malformed reply drops the prepared player and its disk cache), and writes to the box time out.

### ADR-0020: PolyForm Noncommercial 1.0.0 instead of MIT; AI-assistant files kept out of the repo (2026-11-26)
**Context:** the owners want anyone to be able to fork, remix and share the app, but not to use it commercially. MIT allows commercial use. Separately, the AI coding assistant's instruction file (`CLAUDE.md`) was committed, which the owners don't want in the repository.
**Decision:** license the project under **PolyForm Noncommercial 1.0.0** (a software license: use, modify, fork and distribute for any noncommercial purpose, with the `Required Notice` line kept). Creative Commons NC licenses were rejected because CC advises against them for software. `CLAUDE.md` was removed from every commit of our branches and tags by a history rewrite; the contributor rules and doc map it held now live in `CONTRIBUTING.md`, and `CLAUDE.md`, `CLAUDE.local.md` and `.claude/` are gitignored.
**Consequences:** copies obtained while the project was MIT-licensed (published commits before this change) keep the MIT grant for those versions; the new license applies from this commit on. Third-party components keep their own licenses (Qt and FFmpeg LGPL, the MIT-licensed palettes and astring, etc.), which are compatible with distributing our code noncommercially. Changing the license needs the agreement of every copyright holder listed in the Required Notice.

### ADR-0023: Audio cache v2: keyed file names, video id bound into the AAD, v1 migration (2026-11-26, M6 security pass)
**Context:** the M6 review found that `SHA256(videoId).ytmc` names let anyone with file access confirm whether a given track is cached (hash the id, look for the file), and that v1's AAD didn't include the video id, so a ciphertext file copied over another track's name decrypted fine.
**Decision:**
- File name = `hex(HMAC-SHA256(NameKey, videoId))`, NameKey = HMAC-SHA256(cache key, `"ytm-desktop.cache.name.v1"`). The AES-GCM key itself stays the DPAPI-protected master key, so v1 files remain decryptable for migration. The HMAC label keeps the two uses apart.
- `.ytmc` v2 appends `u16 len || videoId` to every chunk's AAD. The header (magic + version) was already in the AAD, so the version is pinned too. Chunk 0 is authenticated at open, so a swapped file is dropped from the inventory instead of failing mid-play.
- Inventory v2 = `{"format":2,"entries":[...]}` sealed with AAD `ytm-desktop.inventory.v2`. A v1 inventory (bare array, empty AAD) triggers a one-time migration: **pinned** entries are re-sealed as v2 under their new name, **unpinned** entries are dropped, because they are only cache and re-encrypting up to 2 GB at startup would stall it. Then every `.tmp` and every unreferenced `.ytmc` is deleted.
- Key, inventory and `.ytmc` files are written through `AtomicFileWriter` (temp, `FlushFileBuffers`, `MoveFileExW(REPLACE_EXISTING | WRITE_THROUGH)`). `AesGcm::RandomBytes` returns `Result` and fails on any `BCryptGenRandom` error.
**Consequences:** upgrading from a pre-M6 build keeps offline downloads and loses the plain play cache once. Names and inventory reveal nothing without the user's DPAPI context (an infostealer running as the user still can, as with cookies; see SECURITY threat model).

### ADR-0021: Sign-out wipes the shared WebView2 profile; the fallback keeps sharing it (2026-11-26, M6 security pass)
**Context:** sign-out deleted `cookies.bin` and called `remove_all` on `<local>/webview2-login`, ignoring the error. The fallback player kept that profile open on its own STA thread and Chromium keeps files locked, so the delete failed silently and Google's session cookies survived sign-out. The pass also asked whether the fallback should get its own ephemeral profile.
**Decision:**
- `DeleteLoginProfile` returns `Result<void>`. It clears all browsing data through a short-lived hidden WebView2 (`ICoreWebView2Profile2::ClearBrowsingDataAll`), closes it, waits for `ICoreWebView2Environment5::BrowserProcessExited` (15 s cap), then deletes the folder with bounded retries (`RemoveProfileDirectory`, 20 x 250 ms). Clearing first means a folder that still can't be deleted holds no session.
- `Engine::SignOut` first stops and joins an open login window (`LoginOptions::StopToken`), blocks `GetFallback`, detaches the fallback from the controller (`PlaybackController::DetachFallback`) and destroys it, then wipes. A failure is returned as `IoError` after everything else is signed out, and logged as a Warning.
- **No ephemeral fallback profile.** The fallback exists to play *as the signed-in user* (free accounts must get their ads and account; Premium falls back when native breaks), which needs the login cookies. An ephemeral profile would mean either playing signed out or copying cookies into a second profile, which doubles the on-disk session and the wipe surface. Sharing one profile and tearing everything down on sign-out keeps exactly one place to wipe.
**Consequences:** sign-out blocks a pool thread for up to ~20 s in the worst case (never the GUI). On a runtime below ADR-0022's minimum the clear step is skipped and only the folder is deleted.

### ADR-0022: A minimum WebView2 runtime version, enforced before any environment exists (2026-11-26, M6 security pass)
**Context:** the login window and the fallback player load google.com and youtube.com in a profile that holds the user's Google session, and the login window is where the password is typed. The WebView2 runtime is the user's Evergreen install, which can lag behind or be pinned by policy. CVE-2026-125350 (Chromium XML use-after-free, exploited in the wild, CISA KEV 2026-11-10) is fixed in Edge Stable 157.0.4341.46. The dev machine had 149.0.4022.80.
**Decision:**
- `WebView2Runtime::MinimumVersion` = `157.0.4341.46`. `CheckInstalled()` runs right before every `CreateCoreWebView2EnvironmentWithOptions` (login window, fallback player, sign-out profile wipe). Below the minimum, or with no runtime, it returns the new `ErrorCode::WebViewOutdated` and nothing WebView2 starts. The UI maps that code to "update Microsoft Edge WebView2". Signed-in Premium playback (native) is unaffected.
- The comparison is our own pure parser (four decimal parts, an optional letters-only channel suffix, unit-tested) **and** the loader's `CompareBrowserVersions`; both must agree. Unparseable versions fail closed.
- The request filter uses `ICoreWebView2_22::AddWebResourceRequestedFilterWithRequestSourceKinds(..., SOURCE_KINDS_ALL)`, so service-worker and shared-worker fetches hit the allowlist too. The plain filter is the logged fallback for a runtime without `_22`, which in practice can't pass the version gate.
**Consequences:** users on an old runtime lose sign-in and the fallback player until they update; cookie import (`login-import`) still works. The minimum is raised at every milestone pass (SECURITY.md checklist). `HardenProcess` removes `WEBVIEW2_*` variables, so the version checked is the machine's real Evergreen runtime and not a planted `WEBVIEW2_BROWSER_EXECUTABLE_FOLDER`.

### ADR-0025: Skin consent is bound to a content digest; live reload of changed skins is a developer mode (2026-11-26, M6 security pass)
**Context:** consent was remembered per skin name, so files swapped after consent (a synced or shared folder, a skin-pack updater, an archive extracted over the folder) ran new code without a prompt. Hot reload made that instant.
**Decision:** consent stores a SHA-256 over the sorted (relative path, size, bytes) of the whole skin folder (`ui.skins.consent: {id: digest}`). Any difference means "not consented": restore stays built-in, `activate()` prompts, and `trust()` refuses if the folder changed since the prompt it answers. A change to the **active** skin stops it and prompts, unless `ui.skins.devMode` is set, in which case consent follows the edits (the editor is the author). Developer mode is settings-only so a running skin can't turn it on. Skins may not contain native code at all (no consent overrides that), and `Qt.openUrlExternally` goes through a per-scheme `QDesktopServices` handler on every registered URL protocol, because Qt has no "all schemes" hook (`QQmlGuiProvider` is private).
**Consequences:** skin authors set developer mode once; users see a re-prompt after any update. Old name-only trust is dropped on upgrade (one extra prompt). The URL guard costs ~100 ms at startup for the registry walk.


### ADR-0030: Search reads the late-2026 flat result shape by grouping rows by kind, and keeps the unfiltered chip set while filtering (2026-11-26, Phase 7.9)
**Context:** an unfiltered YouTube Music search now answers with one `itemSectionRenderer` per result row (mixed songs, albums, artists, videos) instead of category `musicShelfRenderer`s, so the parser returned zero shelves and the page showed only the top result. A filtered search still returns one `musicShelfRenderer`, but its chips point back to "all" (their params are empty), so the filter row would collapse after the first click. Search also had no continuation call, and `ShelfPageModel::fetchMore` re-ran the same search and appended duplicates.
**Decision:** `Pages::ParseSearch` groups flat rows into shelves by kind, in order of first appearance ("Songs", "Videos", "Episodes", "Albums", "Artists", "Playlists", "Podcasts"), with the row type taken from its first subtitle run. `ShelfPageModel` keeps the chip set of the unfiltered search for the same query while a chip is active, and search results stop at the first page (`canFetchMore` is false in search mode). The filter chips are whatever the response offers (Songs, Videos, Albums, Artists, Community and Featured playlists, Podcasts, Episodes, Profiles), behind an "All" chip; the UI never hard-codes InnerTube params.
**Consequences:** the "All" view reads like YTM's categories again. Grouping loses YTM's exact interleaving, which carried no meaning for us. A filtered category shows its first page only (about 20 rows) until the engine gains a search-continuation call.

### ADR-0031: Recent searches live in settings.json on this machine; history rows derive their artwork (2026-11-26, Phases 7.9.1 and 7.10)
**Context:** the suggestions dropdown needs recent searches, and YTM's own search history is account-side. The History page reads `listening.db`, which stores no artwork, and the page must work signed out.
**Decision:** recent searches are local only: `search.recent` in `settings.json` (newest first, at most 20, each at most 200 characters), written on a single background writer so the GUI thread never touches the disk after startup, and clearable one by one or all at once from the dropdown. Network suggestions are debounced (250 ms), cached per normalised prefix (64 entries), and only one request is ever in flight: when it lands, only the latest text is fetched, so a burst of typing costs at most two requests. History rows take the library's thumbnail for that video when the library has one, else the standard `i.ytimg.com/vi/<id>/hqdefault.jpg` still, built only from an id that matches `^[A-Za-z0-9_-]{11}$`, so stored data can't steer the URL; the thumbnail provider's host allowlist still applies.
**Consequences:** recent searches don't follow the user to other devices, and they never leave the machine. Deleting listening history doesn't touch recent searches (they're a separate, visible list). A history row for a song the library doesn't hold shows the video still, which for music videos isn't square cover art.
### ADR-0034: An app-local Fixed Version WebView2 runtime, Microsoft-signed only (2026-11-26)
**Context:** the login window and fallback player require WebView2 157.0.4341.46 or newer (ADR-0022). On machines whose Edge updater is broken (here: update tasks removed, Edge stuck at 146, WebView2 at 149) sign-in was impossible. Microsoft ships a "Fixed Version" runtime that an app can carry and point at with `browserExecutableFolder`.
**Decision:** `WebView2Runtime::CheckInstalled()` prefers a Fixed Version runtime in `WebView2Runtime\` next to the executable, only if `msedgewebview2.exe` has a valid Authenticode signature from Microsoft Corporation (WinVerifyTrust plus signer-organisation check) and meets the minimum; otherwise it falls back to the Evergreen runtime. No setting or environment variable can name another folder (HardenProcess still clears `WEBVIEW2_BROWSER_EXECUTABLE_FOLDER`). Every environment creation passes the chosen folder. Dev builds link a verified runtime with `tools/webview2-fixed.ps1`, which checks the CAB's signature, every binary's signer, grants the AppContainer SIDs read/execute (Chromium's sandbox needs it outside Program Files) and creates `WebView2Runtime` junctions next to the app, CLI and test executables.
**Consequences:** sign-in works on machines with a broken Evergreen updater. A fixed runtime never updates itself, so shipping one makes us responsible for it: the minimum version gate still applies (an outdated bundled runtime is refused, not used), and if the installer (Phase 9.10) bundles one, every Edge security release requires a new app release. The default for releases stays Evergreen; the bundled runtime is an option, decided at 9.10.

### ADR-0032: One shared context menu behind a QML singleton; ids are validated before menus act (2026-11-26, plan 7.11)
**Context:** every page (Home, search, playlists, albums, artist, library, queue, and pages other agents build in parallel) needs the same track and card actions. The old design wired a `trackMenu`/`cardMenu` signal per page and left the menu to each page, so nothing had one.
**Decision:**
- `TrackRow` and `Card` open the menu themselves (right-click, Menu key, the "more" button) through the `ItemMenus` QML singleton, unless `autoMenu: false`. The shell creates one `MenuHost` (TrackMenu, CardMenu, PlaylistPicker) and registers it as `ItemMenus.host`; without a host (tests, skin previews) the calls return false. Pages and skins call `ItemMenus.openTrack(track, item, x, y)` / `openCard(...)` for anything else. Delegate `model` objects are copied into plain maps first, so C++ always receives a `QVariantMap`.
- The actions live in a new C++ singleton `Actions` (ActionBridge), not in EngineBridge, so the parallel page work doesn't fight over one file. Every id from QML is checked (`[A-Za-z0-9_-]`, 11 characters for a video, 2..128 otherwise, `MPRE`/`UC` prefixes for album/artist links) before it reaches the engine or the clipboard. A share link is built only from such an id and only as a `https://music.youtube.com/...` URL; anything else copies nothing.
- "Download" pins a track: `Engine::SetDownloaded` fetches it first if it isn't cached (signed in only: a signed-out stream stops after a minute, ADR-0017). Titles of downloads are looked up in memory (this session's downloads, then the library snapshot) and never written next to the sealed cache inventory, which exists so nobody can list what is cached (ADR-0023).
**Consequences:** a page that wants a custom menu sets `autoMenu: false` and handles `menuRequested`. `Qt.point` and other `Qt.*` helpers are avoided in the menu code (they fail in the static module, see QT_UI.md 6.4).

### ADR-0033: Settings go through an allowlist of typed keys; startup-only keys are read by main() (2026-11-26, plan 7.12)
**Context:** the settings page needs to write audio, cache, sync, startup, Jam and log settings. QML and skins share the process, the file is also written by ThemeManager and SkinManager, and a hand-edited `settings.json` must never crash startup. Some engine options (quality, output device, exclusive mode, cache size) are fixed when the engine is created.
**Decision:**
- `AppSettings` (SettingsBridge) accepts only the keys in `SettingsBridge::Specs()`, each with a type, range or choice list, plus `logs.levels.<registered category>`. `setValue` validates, then **loads, sets and saves** (so ThemeManager's keys survive), then applies the change live where the engine can (`SetLoudnessNormalization`, `SetCrossfadeSeconds`, `SetAudioCacheLimit`, log levels, the sync timer). Stored values that fail their spec read as defaults.
- The new keys join `Settings`' known-key list, so a type-confused file is quarantined at Load like the theme keys, and `Set()` never indexes into a scalar.
- `main()` loads the file before `Engine::Create` and maps it into `EngineOptions` (`ApplyToEngineOptions`) and the Logger (`ApplyLogLevels`). The UI marks those keys "applies after a restart" instead of rebuilding the audio pipeline on the fly.
- The Jam server URL is stored only, and only as `https://` or `wss://` with a host, no credentials and no fragment. "Open logs folder" takes no argument from QML; the folder is registered with ExternalUrlGuard like the skins folder.
- Honest stubs: the codec preference and gapless are stored but not yet used by the engine (`// TODO` in Specs(): AAC-only decoding; the controller doesn't pre-queue into `Player::QueueNext`). The page says so.
**Consequences:** adding a setting means adding a Spec (and a known key). A periodic library sync (default hourly, signed in only) now runs from the app; it goes through the engine's RateLimiter like F5.

### ADR-0035: No PoToken minting; the native path stays Premium-only (2026-11-26, plan 3.3)
**Context:** signed out, googlevideo cuts native streams after about a minute without a GVS PoToken (ADR-0017). Minting one means running Google's BotGuard challenge in our sandbox: a large, fast-moving, adversarial piece of JavaScript.
**Decision:** don't build it. The Premium run showed a signed-in Premium session gets full-length 141/774 streams with no PoToken. Signed-out and free users use the fallback player, which plays full tracks with ads (the plan's ToS stance).
**Consequences:** no BotGuard code to maintain or sandbox. If Google starts requiring PoTokens for Premium, the startup canary fails and the app falls back automatically; 3.3 is then reopened with the bgutils approach.

### ADR-0028: In-playlist search filters locally: the engine SearchEngine for synced playlists, a folded token filter for everything else (2026-11-26, plan 7.7.2)
**Context:** the original design doc's headline feature is searching inside a playlist. YTM has no endpoint for it, and a network round trip per keystroke would both feel slow and hammer the account (CONTRIBUTING rule 6). The engine already has a typo-tolerant SearchEngine over the synced library, but public playlists, albums and anything not synced aren't in it.
**Decision:** `CollectionPageModel.filter` never touches the network. If the playlist is in the library snapshot (`LibrarySnapshot::FindPlaylist`), the query goes to `Engine::SearchLibrary(query, playlistId)` and the hits are mapped back onto the page's own list by position, falling back to video id when the synced copy has drifted; otherwise (albums, public playlists) a local filter requires every query word to appear in title + artists + album after NFKD case and diacritic folding. Matches are shown in playlist order, not relevance order, and playing a match plays the whole list from that track. Reordering is refused while a filter is active. `filterSource` tells the UI which path answered.
**Consequences:** instant results for any list the page has loaded (up to 5000 tracks). Library playlists get typo tolerance; others need exact (folded) substrings. A playlist edited elsewhere since the last sync still filters correctly, because hits resolve against the page's list.

### ADR-0029: Batch offline downloads run on one sequential worker; owner edits are optimistic (2026-11-26, plan 7.7.1, 7.7.3)
**Context:** "Download" on a playlist can mean hundreds of tracks. Running one `SetDownloaded` task per track (ADR-0032's per-track menu action) on the 4-thread TaskPool would fetch four streams at once and starve browse requests. Separately, playlist edits (remove, move, rename, privacy) need a signed-in owner and take a round trip each.
**Decision:**
- `OfflineDownloader` (engine/Cache) owns one worker thread and a de-duplicated queue: already-cached tracks are only pinned, the rest are fetched one at a time through `DownloadStream`, stored and pinned. It refuses signed out (ADR-0017) and reports a batch through `Events::DownloadProgressChanged` (done, total, failed, last error). `Engine::DownloadTracks/RemoveDownloads/IsDownloadPending` expose it; the per-track `SetDownloaded` stays for the context menu. `IsDownloaded` now reads one inventory row (`AudioCacheManager::IsPinned`) instead of copying the inventory, since a playlist page asks once per track.
- Owner edits apply to the rows immediately and go to `Engine::EditPlaylist`; on failure the page reloads from the server and shows the error as a toast. The controls exist only when the editable header was parsed (YTM sends it to the owner only) and the session is signed in. A move is sent as YTM's "move before" with the entry now following the moved track (none = to the end).
**Consequences:** a long download never competes with browsing, and progress is observable. A failed edit flickers back to the server state rather than leaving a wrong list. Without an account on the dev machine, edits and downloads are verified with injected test doubles; the signed-in run is a manual check for the M7 pass.

### ADR-0026: Player view state lives in a QML singleton; seeks and ratings are optimistic (2026-11-26, plan 7.1, 7.2, 7.3, 7.13)
**Context:** the player bar, Now Playing, the queue drawer and the mini player all open each other and link to artist/album pages, and a skin can replace the player bar. The seek bar snapped back to the old position for up to a second after a seek (the engine reports position at ~1 Hz and the 250 ms poll could still read the pre-seek clock), and a like waited a round trip before the icon changed.
**Decision:**
- `PlayerUi` (`app/qml/player/PlayerUi.qml`, `pragma Singleton`) holds only view state: `nowPlayingOpen`, `nowPlayingTab`, `queueOpen`, `miniPlayerOpen` and the shell's `router`, plus link helpers (`openArtist`, `openAlbum`, `openContext`). Now Playing and the drawer are mutually exclusive (Now Playing has its own Up next). A skin's PlayerBar uses the same singleton, so it can open every surface.
- `PlayerBridge.seek` sets `position` to the target at once and ignores snapshots further than 1.5 s from it until the engine catches up, the track changes or 3 s pass. `PlayerBridge.rate` updates `like` immediately, remembers the rating per video id for the session (queue items keep the status they were parsed with), and reverts with a toast if the engine refuses. Signed out, rating and "save queue as playlist" explain that sign-in is needed instead of failing.
- Volume and mute persist in `settings.json` (`playback.volume`, `playback.muted`), as does the mini player position (`ui.mini_player.*`); writes are debounced and read-modify-write so other owners' keys survive. The mini player is a frameless `Qt.Tool` window that stays on top, moves through `startSystemMove()` (Aero Snap keeps working), and only reuses a saved position that is still on a connected screen.
**Consequences:** no C++ for pure UI state, and the bridges stay testable without QML. A seek the engine rejects shows the target for up to 3 s before snapping back.

### ADR-0027: Output devices switch live in the Player; buffered ranges are byte fractions; Related loads lazily (2026-11-26, plan 7.1.3, 7.1.4, 7.2)
**Context:** the device picker should act immediately (the settings key was startup-only). The seek bar needs a buffered range, but the native path streams through `RangeFetcher` (bytes), not time. The Related tab costs two InnerTube requests per track.
**Decision:**
- `Player::SetOutputDevice` stops the miniaudio device and starts a new one with the current format. The decode thread, ring buffer and position clock are untouched, so audio resumes at the same sample after a few ms. It runs on the playback worker like Load/Stop, so it never races them. The player bar and the Settings page share one source of truth, the `playback.output_device` key in `AppSettings`, which now calls `Engine::SetOutputDevice` when it changes.
- Buffered ranges are the fetcher's merged byte ranges divided by the stream size. Audio streams are near-constant bitrate, so that's accurate enough for an indicator; cached tracks report the whole range, and the fallback (YouTube's own player) reports none rather than guessing.
- `RelatedModel` fetches only while the Related tab is visible, once per video id, keeps at most one request in flight, and never retries an error on its own (Retry button).
**Consequences:** a device switch during exclusive mode reopens exclusive (or falls back to shared, as at load). The indicator can be off by a few percent on VBR streams.

### ADR-0036: Unrecorded Connect is built on the Jam server (2026-11-26, plan 10.10)
**Context:** the user asked for Spotify Connect–style playback: move the current song between their own devices and control one device from another. The Jam (Phase 10) already needs a real-time server, a sync protocol, clock sync, a transition handshake and device identity.
**Decision:** Connect is a private, single-user "group" on the same server and protocol, not a separate service. Group membership comes from pairing devices (QR or one-time code), because the server can't verify a Google account. Each device streams with its own YouTube Music session; nothing account-related travels through the server. The phone gets a remote-control web app first; playback on a phone waits for a mobile client.
**Consequences:** one server to host and secure, and Connect reuses the drift controller and transition handshake for smooth handoffs. It lands with Phase 10, after the Jam core.

### ADR-0037: Playlists load whole, in the background, into a shared store (2026-11-26, plan 7.7)
**Context:** the user: a playlist "didn't load the entire playlist, just a chunk of it … why not already have the whole playlist in". Two causes: YTM had moved the continuation token into a `commandExecutorCommand`, so every playlist (and every synced library copy) stopped at 100 tracks; and the page waited for one call that fetched everything before showing anything. Loading on scroll was explicitly rejected by the user. Very long playlists (5000+) must not stutter, and the account must not see bursts.
**Decision:**
- The parser reads the wrapped token (and skips the "2.8k views" part of public playlist headers). The engine gets `GetPlaylistFirstPage` and `GetPlaylistContinuation` (API v3, additions only).
- An app-side `CollectionStore` owns every playlist/album list: first batch shown at once, then each continuation requested only after the previous reply is handled, so one request at a time through the RateLimiter. Rows are appended per batch with one `beginInsertRows`. A page shows "Loading all N songs… M so far" and, if a batch fails, keeps what loaded with "Try again" (resumes from the failed token).
- The store, not the page, owns the fetch: leaving and reopening continues it, and reopening a loaded list is instant from memory (bounded LRU: 16 lists / 60,000 tracks, never evicting one on screen, loading or feeding the queue). A list shown from memory or the synced library is refreshed with one request (first batch); only a changed count or changed first tracks triggers a full fetch into a staging copy that is swapped in at the end, so the list never jumps mid-load. Refreshes are at least 30 s apart per list. A library copy shorter than its count (synced before the fix) is shown and then loaded in full, and the incremental sync now re-fetches such copies.
- `CollectionPageModel` no longer materialises rows: `data()` reads the track, and the filter's folded text is computed on the engine worker that delivered the batch. Play/shuffle use what's loaded; the queue then grows with later batches through `QueueModel::ExtendContext`, which refuses once the user plays something else. A download started mid-load also queues the later batches.
- Albums still load in one request (YTM lists every track on the album page).
**Consequences:** the whole list is there within seconds (about a request per 100 tracks, paced by the RateLimiter), the in-playlist search, counts, duration, play/shuffle and download cover all of it, and a 5000-track list costs the GUI thread one insert per batch. Memory holds full track lists for recently opened playlists. The synced library copy itself is still only refreshed by the library sync, not by the page.

### ADR-0038: On a playlist page the title-bar search searches that playlist (2026-11-26, plan 7.7.2)
**Context:** the user: "my first instinct when I see a search bar in a playlist is that it lets me search within the playlist", with a way to go on to YouTube Music when the song isn't there, optionally automatic.
**Decision:**
- A page that offers a search scope (`searchScopeName`, `setSearch`, `searchNoMatches`, `searchComplete`, `focusResults`) turns the title-bar field into its filter: placeholder "Search in <name>", every keystroke filters locally (ADR-0028's filter, no network, no suggestion requests), Enter moves into the results, or searches YouTube Music when nothing matched. "Search YouTube Music" next to the field runs the same text globally. The playlist page's own search field is gone; Ctrl+F lands in the title-bar field.
- With no match the page shows "No matches in this playlist: Search YouTube Music for '<text>'" (with "yet (still loading)" while batches arrive).
- `search.playlistFallbackToGlobal` (Settings > General, default off) searches YouTube Music by itself, 900 ms after typing stops, only once the playlist is fully loaded (a later batch could still match).
- Leaving the page clears its filter text; handing a query to the global search keeps it in the field.
**Consequences:** one search box with an obvious meaning per page; global search stays one click (or Enter) away. Other pages keep the global behaviour unchanged.

### ADR-0039: Optimistic UI: every action answers in the next frame (2026-11-26, user report "everything is laggy")
**Context:** the user found the app laggy and asked for an optimistic UI. Measured: in release the GUI thread never stalled during normal use, but actions waited for the network. Clicking Play showed nothing for 1.3 s (4.1 s in debug when the first track was unplayable), each "next" waited for its stream, and fast "next" presses resolved every skipped stream in turn. In debug, building pages and the hidden queue views stalled the GUI thread for 300 to 900 ms per action.
**Decision:**
- Actions whose outcome is known are applied at once by the bridge or model and reverted with a toast if the engine refuses: like/dislike, subscribe, seek, play/pause, queue edits, add to playlist.
- Playback requests are optimistic in the engine, not only in the UI: `PlaybackController` moves the queue and publishes the requested item as `Loading` on the caller's thread, and loads only the newest request (a generation counter). The UI needs no guessing about shuffle, repeat or the end of the queue, and other clients (the CLI, Jam later) get the same behaviour.
- Where content must come from the network, show what we already have: the clicked card's art, title and subtitle travel in the route's props (`PagePlaceholder`, `TrackListPage.seed`), plus skeletons. Pages and the Now Playing and queue surfaces are built asynchronously or on first use.
- A visible "still working" signal (a `Spinner` ring around the play button) whenever the guess is waiting on the network.
**Consequences:** `PlaybackController`'s change callback can now run on the caller's thread (deliveries are serialised, so ordering holds). "Previous restarts after 3 s" uses the last published position, at most one tick old. An optimistic state can be briefly wrong (a like that fails flips back with a toast). The remaining stalls are debug-only page construction inside Qt (one incubation slice per view); release builds don't stall.


### ADR-0040: One timing model for LRC, YTM timed lyrics and the lyrics cursor (2026-11-26, plan 8.2, 8.3)
**Context:** synced lyrics arrive as LRC text (LRCLIB) or as cue ranges (YouTube Music's `timedLyricsData`). Both mark instrumental stretches (an empty `[mm:ss.xx]` line in LRC, a `♪` line from YouTube), most LRC lines have no end, and the view needs a gap indicator and verse grouping that agree with each other. The text is untrusted network data.
**Decision:**
- Every source is normalised into `Lyrics::Document` by the engine. Empty or music-note-only timed lines are not displayed: they end the line before them and start a new verse.
- `EndMs` is the next line's start, an explicit end (instrumental marker, trailing word stamp `<mm:ss.xx>`, YouTube cue end) or the track's end. A line that runs right up to the next one counts as sung for at most 8 s (`LineHoldMs`); after that it is "long past".
- A stretch with no sung line over 4 s (`GapThresholdMs`) is a gap: `Lyrics::Locate` reports `bInGap`/`GapProgress` and the parser starts a new verse there. A long intro is a gap too; after the last line there is none (nothing is coming). Both thresholds live in one private header, so the parser and the cursor can't disagree.
- `[offset:]` is folded into the times at parse time (LRC sign: positive = earlier). The user's nudge stays in `Document::OffsetMs` (positive = later) and is applied by `Locate`, so changing it never re-parses.
- The parser never throws: caps on input size (1 MiB), source lines (20,000), output lines (5,000), stamps per line (64), words per line (256) and line text (2 KB, cut on a code point). Minutes have at most five digits, so a stamp can't overflow, and every time is clamped to 0..24 h. Invalid UTF-8 becomes U+FFFD and control characters are dropped before anything else reads the text. `Locate` bounds every time it reads, so even a corrupt document can't overflow it.
**Consequences:** the view gets one cursor that already knows about gaps, words and the nudge. A sung line longer than 8 s followed by a pause over 4 s can show the gap dots early; the threshold is one constant to tune.

### ADR-0041: YouTube Music timed lyrics come from the ANDROID_MUSIC client, without the account (2026-11-26, plan 8.1.1)
**Context:** the WEB_REMIX `browse` of a lyrics page (`MPLYt…`, from `next`) only returns plain text. ytmusicapi and similar projects report that the mobile music clients get `timedLyricsData`. Spike (2026-11-26, 5 requests through the RateLimiter, two popular tracks): `browse {"browseId": "MPLYt…"}` sent as `ANDROID_MUSIC` 7.21.50 (client id 21) to `music.youtube.com`, signed out, answers `contents.elementRenderer.newElement.type.componentType.model.timedLyricsModel.lyricsData` with `timedLyricsData[]` (`lyricLine`, `cueRange.startTimeMilliseconds`/`endTimeMilliseconds` as strings, `♪` for instrumental stretches) and `sourceMessage` ("Source: Musixmatch"). Both tracks had timed lyrics. The answer is large (~640 KB, mostly experiment flags).
**Decision:**
- `ClientProfiles::AndroidMusic()` with `bSupportsCookies = false`: the lyrics page is public, and the account is never presented through a client it doesn't use. The browse id still comes from the normal signed-in `next`. `MusicApi::GetTimedLyrics` goes through `InnerTubeClient::PostAs`, so it is rate-limited like every other call.
- `Lyrics::ParseYtmTimedLyrics` reads only the fields above, type-checked, nine-digit times, capped count; anything else is "no timed lyrics" and the chain moves on.
- The committed fixture (`tests/fixtures/synthetic/lyrics_timed_android.json`) keeps the real shape and timings with synthetic text (no copyrighted lyrics, no tracking params); the raw captures stay in `local/`.
**Consequences:** the best source (exact video, licensed) works signed in or out. If YouTube retires the client version or moves the field, the provider returns nothing (drift is logged) and LRCLIB/plain lyrics take over; the fix is the version string in `ClientProfile.h`.

### ADR-0042: LRCLIB is an opt-out third party with a pinned host and a ±2 s duration match (2026-11-26, plan 8.1.2)
**Context:** LRCLIB (`lrclib.net`) fills in where YouTube has no timed lyrics. Using it sends the track's title, artist, album and duration to a third party, and its answers are user-contributed.
**Decision:**
- `/api/get` first (the server matches title, artist, album and duration within ±2 s), `/api/search` on a 404 or an unknown duration. Search candidates must have the same title after normalisation (or one containing the other), our artist inside theirs, and a duration within ±2 s (`DurationToleranceMs`, the same tolerance LRCLIB's own get uses; a different cut or edit of a song is usually further off).
- Host pinned (`https://lrclib.net/api/` built in the provider, checked before sending), redirects off (`HttpRequest::bFollowRedirects`), 512 KB / 2 MB response caps, JSON depth 16, type-checked access only. User-Agent `Unrecorded/<version>`; no cookies, no account or machine data. Its own rate limiter (burst 2, 1/s).
- `lyrics.lrclib` (default on) turns it off; `Engine::SetLrclibEnabled` applies it live, and nothing is sent while off.
- Confidence scale 0..100: YTM timed 100, LRCLIB get synced 90, search synced 80 (exact) / 60 (loose title), YTM plain 50, LRCLIB plain 45 (get) / 40 (search). The chain stops at the first answer ≥ 70 and otherwise keeps the best ≥ 40.
**Consequences:** unsynced YouTube lyrics beat LRCLIB plain text, and a loose LRCLIB match only wins when nothing better exists. LRCLIB's newer word-level `lyricsfile` (YAML) is not read yet.

### ADR-0043: Lyrics cache with TTLs and negative entries; nudges in a separate roaming file; position from the sample clock (2026-11-26, plan 8.1.4, 8.2.3, 8.3.1)
**Context:** a lyrics lookup costs up to four requests (`next`, YTM timed, LRCLIB get/search, YTM plain), and most plays repeat tracks. Providers improve over time (LRCLIB gains synced versions). The user's nudge must survive cache clears. The view needs the playhead every frame, but the snapshot ticks at ~1 Hz and `GetSnapshot` takes the controller's mutex.
**Decision:**
- `LyricsCache`: one JSON file per track in `cache/lyrics`, named by SHA-256 of a fixed label plus the video id (ids are validated first; the raw id never reaches the file system). Entries keep `Origin` and `Attribution`. TTL 30 days for synced, 7 days for unsynced (a synced version may show up), 1 day for "no provider has lyrics". A failure of every provider is not cached. Loads re-validate like network data and delete bad files; the folder is pruned (temp files, older than 30 days, more than 5,000 entries) once per run.
- `LyricsOffsetStore`: `lyrics_offsets.json` in the roaming data folder, keys hashed the same way, values rounded to 50 ms and clamped to ±10 s, 0 removes. Not part of the cache entry, so a refresh or a cleared cache keeps the nudge.
- `LyricsService` runs the chain and lets concurrent requests for the same track share one run; other tracks never wait.
- `Engine::GetPlaybackPosition` reads the native Player's atomics directly through `PlaybackController::GetLivePosition` while the native backend owns the current track (a flag set when snapshots are published), else the last published position. Lock-free.
**Consequences:** a repeat play shows lyrics with no network at all. Plain lyrics are re-checked weekly. The fallback player's position is still ~1 Hz (it comes from the page), so lyrics there step instead of gliding; it is the emergency path only.

### ADR-0044: The lyrics view syncs with one C++ tick per frame behind a backend seam (2026-11-26, plan 8.3.1, 8.4)
**Context:** the user had found the app laggy, so per-frame lyrics work had to be close to free. The engine half of Phase 8 (providers, LyricsCache, `Lyrics::Locate`, the precise clock) was being built in parallel against the `Lyrics.h` contract.
**Decision:**
- `LyricsModel` (app) takes a `LyricsBackend` of four function objects (Fetch, SetOffset, Clock, Locate), built in one place (`MakeEngineLyricsBackend`). It maps them to `Engine::GetSyncedLyrics`, `SetLyricsOffset`, `GetPlaybackPosition` and `Lyrics::Locate` (wired at the Phase 8 merge).
- A `FrameAnimation` calls `tick()` once per frame. The tick interpolates the playhead from the last clock read with a monotonic timer, reads the clock at most every 100 ms, ignores reads within 30 ms of the prediction and reads that repeat (a coarse clock), and re-anchors on anything else (seek, stall). It calls Locate once and emits three separate signals (line, word, fill) so a frame re-evaluates one binding.
- The model keeps the document with `OffsetMs = 0` and asks Locate for `position - offset`, so the result is the same whether or not the engine's Locate also applies `Doc.OffsetMs`. Clicking a line seeks to `StartMs + offset`.
- Line-timed lines are filled word by word by character count, so the view has one fill shape for both kinds of timing (a karaoke wipe that is exact for word-timed lines and smooth for line-timed ones).
- The background is a four-colour mesh gradient in one fragment shader (Qt ShaderTools at build time), animated by a `NumberAnimation` on a uniform; the same shader with a fixed phase is the "mesh still" share card.
**Consequences:** the merge with the engine half was four lines. Rows are a ListView of stable delegates (a Flow of word items); activating a line scales it without reflow because the Flow is laid out at the scaled width. Lyrics must stay plain text (`Text.PlainText` everywhere).

### ADR-0045: The share sheet uses C++/WinRT from the Windows SDK and writes nothing to disk (2026-11-26, plan 8.6.2)
**Context:** Windows' share sheet for a desktop window goes through `IDataTransferManagerInterop` and WinRT types (`DataTransferManager`, `DataPackage`). Many share targets take only storage items, which usually means a temporary file.
**Decision:** use C++/WinRT headers from the Windows SDK in one platform file (`ShareSheetWin.cpp`, no Qt there; a stub elsewhere). The package carries the PNG as a bitmap from an in-memory stream and as a **streamed** `StorageFile` (`CreateStreamedFileAsync`) whose bytes come from memory, plus the title and artist as its title and description. One `DataRequested` handler per window reads the latest payload. Exceptions are caught inside the handlers.
**Consequences:** no temp files to clean up or leak; the only file the feature writes is the one the user picks in Save. C++/WinRT adds compile time to that one file only.

### ADR-0046: Share cards fit their text in C++ and offer a tall card or pages past a readability floor (2026-11-26, plan 8.5.4)
**Context:** selections have no line limit, but a card must stay readable, and multi-page saves need to know where pages break.
**Decision:** `ShareCardRenderer.fitLyrics` measures with `QTextLayout` (the same wrapping as QML `Text.Wrap`, line height 1.18, a 3 % safety margin) and bisects the largest size from **32 down to 16 units on a 360-unit card** (96 to 48 px in the 1080 px export; 16 units is about 4.4 % of the card width, the floor for reading on a phone). Below the floor the user picks: a **tall card** (the card grows to fit at 16) or **pages** (packed at 16, whole verses kept together where they fit, longer verses split by lines). Save writes every page (`name-page-1.png` …, never overwriting); Copy and Share use the page shown. Cards use their own palette, not theme tokens, because they leave the app.
**Consequences:** the preview, the export and the page split agree (the golden test guards the rendering). Text.Fit was not used: it can't tell us where pages break.

### ADR-0047: Windows integration is small Win32 classes behind one coordinator; the tray is Shell_NotifyIcon, toasts are tray balloons (2026-11-26, plan 9.1 to 9.6)
**Context:** Phase 9 adds SMTC, hotkeys, a tray icon, the taskbar toolbar, single instance, autostart, keep-awake, notifications and Discord. The brief suggested QSystemTrayIcon and allowed either Qt's tray `showMessage` or a WinRT toast. QSystemTrayIcon lives in Qt Widgets and needs a QApplication: the app is pure Qt Quick on QGuiApplication, so it would add Qt6Widgets.dll, a widget style plugin and memory against the 9.7.2 budget. A WinRT toast from an unpackaged app needs an AppUserModelID registered through a Start-menu shortcut (or a COM activator), which the per-user installer doesn't create yet.
**Decision:**
- One QML singleton, `WindowsIntegration` (`Desktop`), owns everything and reads PlayerBridge and AppSettings signals. Each OS feature is a small class under `app/*/Platform/Win` with a Qt-free interface; the portable logic (link parsing, argument grammar, hotkey chords, Discord framing, state mapping) is pure and unit-tested.
- Tray: `Shell_NotifyIcon` (NOTIFYICON_VERSION_4) on a hidden tool window, native popup menu, re-added on `TaskbarCreated`.
- Track-change notifications: `NIF_INFO` balloons on that icon (Windows 10/11 shows them as toasts, honours quiet hours, needs no AUMID). Off by default, and only when the window isn't in front.
- Native pieces start in `Attach()`, called by `main()` once Main.qml exists, so QML tests that instantiate the singleton stay passive.
**Consequences:** no new DLLs and no QApplication. Our tray menu is the plain Win32 menu (light theme only). Rich toasts (artwork, buttons) would need the AUMID work; revisit with the 9.10 installer.

### ADR-0048: Links: `unrecorded://`, a closed command-line grammar, a strict allowlist, and a single instance over an ACL'd, acknowledged pipe (2026-11-26, plan 9.5)
**Context:** the roadmap named the protocol `ytmdesktop://`, but the app is now Unrecorded. Custom protocol handlers in desktop apps are a classic remote entry point: CVE-2018-1000006 (Electron: a URL smuggled Chromium flags past the handler's quoting), CVE-2021-43905 (the `ms-officecmd:` handler injected `--gpu-launcher` into Teams), CVE-2019-1636 (Webex). Second launches must reach the first instance without letting another process spoof either side.
**Decision:**
- Protocol `unrecorded://`, registered per user under `HKCU\Software\Classes` only when the user turns it on (Settings > Windows), removed when turned off, command `"<exe>" --url "%1"`.
- The command line is a closed grammar: nothing, `--autostart`, or `--url <link>` with nothing after it. Any other shape is ignored entirely (an extra argument means the quoting was broken out of). Qt gets only the program name.
- `LinkRouter::Parse` is the only consumer of link text: ASCII only, no whitespace, quotes, backslashes or control characters, an exact host allowlist (`music.youtube.com`, `youtube.com`, `www.`/`m.youtube.com`, `youtu.be`), no user info or port, known routes only, ids checked for charset and length, duplicate parameters refused. Its output is a router page or an engine call; nothing is handed to a shell, web view or file path.
- Single instance: mutex `Local\Unrecorded.<hash of data dir>.<SID>`; pipe `\\.\pipe\<same>.<session>` with FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_REJECT_REMOTE_CLIENTS and a user-only DACL. The client connects with SECURITY_IDENTIFICATION, checks the server is this exe in this session, sends a JSON array, waits for a one-byte ack. The receiver re-validates everything. The data-folder hash keeps test runs (`YTM_DESKTOP_HOME`) apart from the everyday instance. A second launch never opens the log file (it used to truncate the first instance's log).
- Jam links (`unrecorded://jam/<token>`) are parsed now and answered with "Jam arrives in Phase 10".
**Consequences:** pasting a link into the search box works without any registration. Links the parser doesn't know are refused with one toast; widening it means adding a route and its id check plus a test.

### ADR-0049: SMTC through C++/WinRT from the Windows SDK, artwork as PNG bytes we produced (2026-11-26, plan 9.1)
**Context:** SMTC for a Win32 window comes from `ISystemMediaTransportControlsInterop::GetForWindow`. WRL would work but is verbose; C++/WinRT ships as headers with the Windows SDK we already build with (no new dependency). Windows would also accept a remote artwork URL, fetched by the shell outside our host allowlist and cache.
**Decision:** `SmtcSession` uses C++/WinRT in one translation unit that includes no Qt header, links `windowsapp.lib`, and catches every `winrt::hresult_error` locally. Artwork is the engine's thumbnail-cache bytes, decoded by `DecodeImage` (jpeg/png/webp only, size caps) and re-encoded as PNG, passed through `SHCreateMemStream` + `CreateRandomAccessStreamOverStream` (synchronous: no `.get()` on the GUI STA). The timeline is pushed at most once a second plus on seeks and status changes. A restored queue (idle with a track) shows as Stopped with its metadata.
**Consequences:** the shell's image decoders only see PNGs we encoded. A test reads the session back through `GlobalSystemMediaTransportControlsSessionManager`, so regressions show up in `ctest`.

### ADR-0050: Discord Rich Presence is our own IPC client and needs the user's application id (2026-11-26, plan 9.6)
**Context:** Discord's Game SDK and discord-rpc are third-party code we'd have to vet and ship; the local IPC is a documented, tiny protocol (`\\.\pipe\discord-ipc-N`, frames of opcode, length, JSON). Rich Presence needs an application (client) id; inventing or embedding one would tie every user to an app we don't control.
**Decision:** `DiscordFrame` (pure, tested) plus `DiscordPresence` (one worker thread): connect with SECURITY_IDENTIFICATION, skip pipes served from another logon session, log the server's image name, handshake, wait for READY, then SET_ACTIVITY with only title, artist and timestamps (type "Listening"), at most once per 4 s, latest only. Replies are drained (64 KB cap) and never acted on. Off by default; it stays off while `discord.client_id` is empty. Settings explains how to create an application at discord.com/developers.
**Consequences:** the user must create a Discord application once. Any same-user process can pose as Discord and read the title and artist; that process could already read them from the screen, so this is accepted (SECURITY.md M9 part 1).

### ADR-0051: Global hotkeys are RegisterHotKey, off by default; media keys belong to SMTC (2026-11-26, plan 9.2)
**Context:** media keys reach the active SMTC session already; registering them as hotkeys too would fire twice or steal them from other players. A global shortcut takes a key combination away from every other program.
**Decision:** five actions (play/pause, next, previous, like, show/hide), all empty by default, stored as canonical text (`hotkeys.*`, validated by `HotkeyChord`). A chord needs Ctrl, Alt or Win (F13 to F24 may stand alone); media keys can't be chosen. Registration uses `MOD_NOREPEAT` on a hidden window; a refusal (1409, already registered) shows as "Another program already uses this shortcut".
**Consequences:** nothing is grabbed until the user asks. A chord owned by another program at our startup stays a conflict until the user picks another one or changes the setting.

### ADR-0052: Live mutation tests skip what they cannot restore exactly, and fixtures drop account-bound tokens (2026-11-26, plan 2.3, 2.4)
**Context:** the 2.4 tests run against the user's real account. Restoring a boolean is not always restoring the state: un-liking and re-liking a song moves it to the top of Liked music, and re-saving an album or re-subscribing reorders the library. YouTube Music history is one entry per track, so removing a test play of a track the user had played would delete their real entry. Recorded responses also carry opaque protobuf tokens (feedback, continuation, params) that can encode the account.
**Decision:** each mutation test reads the original state and **skips** when it can only be restored approximately (already liked, saved or subscribed). The history test removes only an entry it created, and only after proving the track is absent from the whole history (one page, no continuation); otherwise it skips. Reverts run in a scope guard so a failed assertion still restores. Committed fixtures replace every long opaque token with a `<KEY>_SYNTHETIC_<n>` stand-in, on top of `FixtureScrubber`.
**Consequences:** a test can skip on an account where the chosen track or album is already in use; pick another public item then. Fixture tests can't replay a token against YouTube (they never did). A subscription and a history removal show with a lag of seconds, so those tests wait before reading back.

### ADR-0063: Jam identity is self-asserted, held together by a per-install Ed25519 key (2026-11-26, plan 10.3.1, 10.3.6)
**Context:** the plan's doc assumes a "YTM Auth Service" that vouches for who a participant is. There is none: Google won't verify a YouTube Music session for a third-party server, and we never send cookies off the machine (SECURITY.md). Anyone with the join link can claim any display name, avatar or channel id.
**Decision:** each install generates an Ed25519 key pair; the public key is the participant's identity, and continuity of that key is all the server proves. Every connection opens with a server `challenge` (a 32-byte single-use nonce, 10 s to answer); the `hello` signs `unrecorded-jam-v1\nhello\n{session_id}\n{nonce}\n{public_key}`, which binds the room and the connection, so a signature can't be replayed elsewhere. The participant id is `SHA-256("jam-pid", session_id, public_key)[0..16]`: stable within a room, unlinkable across rooms. Display name, avatar URL and channel id are **self-asserted**. The name is NFC-normalised, stripped of control, zero-width and bidi-override characters, and capped at 64 code points. The avatar is kept only for https on `*.ytimg.com` / `*.ggpht.com` with no userinfo or port (otherwise it is dropped, not rejected). The channel id is kept only if it has the `UC` + 22 shape. Host authority is a 256-bit `host_token` returned by CreateRoom, claimed by the creator's first hello and then **bound to that key**; it is rotated on every transfer or failover (`host_granted`, private). REST calls authenticate with that token or a per-connection `participant_token`. Join links are separate 128-bit tokens that the host can rotate. Kick denylists the key in that room.
**Consequences:** the UI must present names as claims, never as verified accounts, and must never treat a channel id as proof. Kick stops a key, not a person: someone can mint a new key and use the link again, which is why `rotate_join_token` exists. Key theft from the install folder is the same-user-malware case already accepted for cookies. Unrecorded Connect (ADR-0036) reuses the key per device.

### ADR-0064: The Jam server uses ws, Node's own TypeScript support and node:test, not uWebSockets.js and vitest (2026-11-26, plan 10.2)
**Context:** the roadmap names uWebSockets.js and vitest. The dependency gate (DEPENDENCIES.md, "Jam server npm packages") found that uWebSockets.js is not on the npm registry, ships as prebuilt native binaries in a git tag with no checksums, signatures or build attestation, and has no binary for Node 25 (ABI 141). vitest pulls 13 direct dependencies plus vite's native toolchain. Node 25 has a WebSocket client but no server.
**Decision:** `ws` 8.23.0 (zero dependencies; the release that fixes the Ping-flood memory DoS), with compression off, 16 KiB frames, `maxPendingAutoPongs: 8` and `noServer` (our HTTP server owns routing, Origin checks and limits). TypeScript runs directly through Node's type stripping (erasable syntax only, `.ts` import specifiers): no build step, no bundler. `tsc --noEmit` (typescript 6.0.3, the last JavaScript compiler; 7.x is native binaries) only type-checks. Tests use `node:test` and `node:assert`.
**Consequences:** one runtime package. Code must stay within erasable TypeScript (no enums, namespaces or parameter properties; `tsconfig` enforces it). If the Phase 11 load test shows ws is the bottleneck, uWS gets built from a pinned source commit rather than taken as a binary.

### ADR-0065: Our own JSON Schema subset validator and type generator for the Jam protocol (2026-11-26, plan 10.1)
**Context:** the protocol is JSON Schema so the server (TypeScript) and the engine (C++, valijson) validate the same contract. ajv, the usual choice, compiles schemas to code with `new Function` (our rule: no eval) and adds four packages; JSON-Schema-to-TypeScript generators bring larger trees.
**Decision:** the schemas use a closed draft-07 keyword subset (`type`, `properties`, `required`, `additionalProperties`, `items`, `minItems`, `maxItems`, `enum`, `const`, `minLength`, `maxLength`, `pattern`, `minimum`, `maximum`, `oneOf`, `$ref` to `definitions`, plus annotations). `server/jam/src/protocol/validator.ts` implements exactly that and **refuses any other keyword at load**, as does the generator `protocol/jam/tools/gen-types.ts`, so nothing can silently depend on a feature only valijson understands. Every object is closed. Patterns must be anchored and free of quantified groups or back-references (ReDoS). Recursion follows the schema, never the data, and errors never echo values. Lower snake_case definition keys are message types; PascalCase keys are helpers. The generated `jam-types.ts` is committed, and `--check` runs in the tests.
**Consequences:** adding a keyword means implementing it in the validator and the generator and checking that valijson supports it. valijson is a full implementation and stricter on some edge cases, which can only make the C++ side reject more, never less.

### ADR-0066: Jam wire semantics: monotonic server time, seq only for state broadcasts, scheduled starts (2026-11-26, plan 10.1, 10.5, 10.6.5)
**Context:** the plan fixes the envelope `{type, seq, ts, payload}` and the gap-triggers-resync rule, but not what `ts` is, which messages count for `seq`, or how a track transition is scheduled.
**Decision:** all protocol times are **server time**: `Date.now()` read once at startup plus `performance.now()` since then. It is epoch-shaped but never steps when NTP adjusts the wall clock; `pong` also reports the raw wall and monotonic clocks. `seq` is per room and assigned by the gateway. **State broadcasts** advance it by one. **Volatile broadcasts** (`playhead`, `reaction_burst`: ephemeral, and the host is left out of its own pulse) and **private messages** carry the current seq without advancing it. A client takes the seq of its first `state_snapshot` as the baseline; any later `seq > last + 1` means a missed state change, and the client sends `resync`. Playback is `{status, item_id, pos_ms, at_server_ms}`: while playing, the position at server time t is `pos_ms + (t − at_server_ms)`, and an `at_server_ms` in the future is a scheduled start. play, seek and skip are scheduled `transition_lead_ms` ahead (750 ms by default, at least 500 ms), which is the track-transition handshake 10.6.5 needs. Skip takes an optional `from_item_id`, so a host auto-advancing at the end of a track can't double-skip.
**Consequences:** the harness's seq-gap check caught the host-exclusion gap before this rule existed; every integration test now asserts gap-free, schema-valid streams. Phase 11's Redis Bus must keep per-room ordering, which Pub/Sub per channel does.

### ADR-0067: One Jam process, orchestrator and gateway split by an in-process Bus; deploy on Node 26 LTS (2026-11-26, plan 10.2, 10.9)
**Context:** Phase 10 is a single node; Phase 11 splits gateway and orchestrator with Redis. The installed Node is 25.9.0, which reached end of life on 2026-06-01 and gets no more security releases.
**Decision:** `server.ts` runs one HTTP server: REST goes to the orchestrator, upgrades to the gateway. The gateway owns sockets, the challenge and signature check, pings (answered locally for the best clock-sync RTT), per-room seq and fan-out. The orchestrator owns every rule and all room state, runs each room's work under a FIFO per-room lock, and writes to the `StateStore` before publishing (write-then-broadcast). They talk only through `Bus` (`InProcessBus`: FIFO, asynchronous, never re-entrant). Timers (failover grace, reaction windows, the idle sweeper) live in the orchestrator process. "Idle" for FR-10 means no accepted command for the TTL, host pulses included. Development and the test suite run on the installed 25.9.0. The Docker image uses **Node 26.13.1 LTS** pinned by digest, and its `test` stage runs the whole suite on that version.
**Consequences:** Phase 11 swaps `InProcessBus` and `InMemoryStateStore` and must move the timers somewhere shared (Redis key expiry or a leader-owned scheduler); the token buckets move to Redis then too. Moving the local toolchain to Node 26 LTS is recommended; nothing in the code needs 25.

### ADR-0071: Our own Ed25519 on CNG's SHA-512, and a DPAPI-protected install key (2026-11-26, plan 10.3.1, 10.6)
**Context:** the Jam handshake signs the challenge with an Ed25519 key (ADR-0063). Windows CNG has no Ed25519: `BCRYPT_ECC_CURVE_25519` is X25519 key agreement only. Vendoring a library (TweetNaCl, libsodium, ref10) would mean a new dependency through the gate for about 300 lines of arithmetic.
**Decision:** `engine/*/Crypto/Ed25519` is our own implementation of RFC 8032 pure Ed25519. It follows the well-known TweetNaCl structure:
- 16 limbs of 16 bits in int64;
- a constant-time swap-add-double ladder over all 256 scalar bits;
- no secret-dependent branches or table lookups;
- SHA-512 from CNG.

Verify (tests only) rejects S ≥ L. Three checks cover it:
- the RFC 8032 §7.1 test vectors;
- a cross-check with Node's `crypto.sign` for a fixed key and the exact hello string;
- every integration test, which is a live interop check against the Node server's `crypto.verify`.

The seed lives in `<Data>/jam-key.bin`: a DPAPI blob of a version byte plus the seed, user-bound, with app-specific entropy, written atomically and created on first use. A file that can't be decrypted is reported and kept, never silently replaced, because identity would rotate unnoticed; the session then uses a temporary key. Headless participants (`ytm-cli jam-client`, tests) use in-memory keys and never touch the file.
**Consequences:** no new dependency. Our signer is security-relevant code: keep the vector tests, and re-run the Node cross-check after any change. Same-user malware can read the key, the same accepted risk as `cookies.bin`.

### ADR-0072: The Jam talks over WinHTTP (WebSocket and REST), separate from the YouTube HTTP stack (2026-11-26, plan 10.6.1)
**Context:** the client needs a WebSocket. The pinned curl 8.23.0 is built with `CURL_DISABLE_WEBSOCKETS=ON` and HTTP(S) protocols only (triplet hardening, ADR-0010), and `curl_version_info` reports `HTTP HTTPS`. Re-enabling WebSockets would rebuild curl for the whole app and widen the surface that the triplet test pins. Windows ships a WebSocket client in WinHTTP (`WinHttpWebSocketCompleteUpgrade`), and the engine already links winhttp.
**Decision:** `IJamTransport` (`engine/Public/Jam/JamTransport.h`) with a WinHTTP implementation in `engine/Private/Platform/Win/WinHttpJamTransport.cpp`:
- **WebSocket:** text frames only. A binary frame closes with 1003, an oversize one with 1009; the cap is 1 MiB.
- **REST:** requests with a 256 KiB body cap.
- **Hardening:** TLS 1.2 or later; cookies, redirects and automatic logon disabled; no Origin header.
- **Proxy:** the system proxy for remote servers, none for loopback.
- **Sessions:** its own. Nothing is shared with `HttpClient`, so a YouTube cookie or token can't reach a Jam server by construction.
- **Schemes:** https/wss everywhere. Plain http/ws only for `localhost`, `127.0.0.1` and `[::1]` (dev and tests), enforced by `JamLink::ParseServerUrl` and again by the transport.
- **Liveness:** the socket has no receive timeout. The client's own watchdog sends a keep-alive ping after 4 s without a received frame and declares the socket dead after 12 s.
**Consequences:** no dependency change, and curl stays WebSocket-free. A non-Windows port needs its own transport behind the same interface.

### ADR-0073: During a Jam the room is the authority over local playback (2026-11-26, plan 10.6, 10.7)
**Context:** the engine's queue and PlaybackController were built for one listener: they auto-advance, skip unplayable tracks and obey the player bar. In a Jam, all of that would make listeners diverge.
**Decision:** while in a Jam, `EngineJamPlayer` takes over local playback:
- **Queue:** the local queue mirrors the room, with the current item plus up to two upcoming ones, so the existing prefetcher downloads the next stream into the encrypted cache ahead of time.
- **Auto-advance:** off.
- **Loading:** through `LoadCurrent`, which never skips an unplayable item. It shows "Unavailable in your region" and stays muted while still following the room.
- **Shuffle and repeat:** switched off, and restored on leave.

The follower re-applies the room state, so a local pause on the player bar doesn't stick while the room plays. The host drives playback from the Jam page (play, pause, skip) and adds songs with "Add to Jam" from any track menu. The host's pause and resume send its actual sample-clock position. Leaving releases the player: the rate goes back to 1.0, and auto-advance and the modes are restored.
**Consequences:** the player bar's transport isn't routed to the room yet, so a host who uses it gets corrected back. A follow-up could route it when `Jam.isHost`. Local queue edits during a Jam are overwritten by the next room change.

### ADR-0074: Sync design: the host is the clock, guests follow its pulse with a median-filtered drift controller (2026-11-26, plan 10.6.2 to 10.6.5)
**Context:** the plan fixes the thresholds (50 ms, 300 ms, ±2%), but not who is the reference, how measurements are smoothed, or how transitions avoid gaps and cut-offs.
**Decision:**
- **Room state:** everyone applies the room's discrete state: the item, pause, seek, and the scheduled start at `at_server_ms`. The start is converted with the clock offset and hit with an exact wake-up.
- **Host:** free-runs after that. Its 1 Hz pulse is read from its own sample clock and stamped `sampled_at_server_ms = server_now()` at the read.
- **Guests:** compare their sample clock with the host's pulse extrapolated to now. Without a fresh pulse from this playback epoch, they compare with `pos_ms + (server_now − at_server_ms)`.
- **DriftController:**
  - It works on the median of the last 5 measurements, taken at 10 Hz.
  - It starts correcting above 50 ms and stops under 20 ms (hysteresis).
  - The rate is proportional, `1 − drift/1.5 s`, capped at ±2%, which removes up to 20 ms/s. So 50 ms closes in about 2.5 s and 300 ms in about 15 s: "1 to 2 s" holds only for the small drifts the controller normally sees.
  - Above 300 ms, once two samples agree, it hard-seeks to the expected position plus an adaptive seek lead. After each seek and its 1.2 s settle, the lead moves by half the residual error, which learns the backend's seek latency.
  - On the fallback backend it is hard-seek-only.
- **Transitions:** the host asks for `skip` with `from_item_id` one transition lead (750 ms) before its track ends, so the next track's scheduled start lands where the current one ends. Listeners keep playing the old track, load the new one parked only 400 ms before its start, then start it on the wake-up.
- **Disconnects:** 10 s of open loop on the local clock, then hold (no corrections) until the reconnect snapshot arrives.
**Consequences:** in the integration tests, simulated players skewed by ±3000 ppm had a worst spread of 16 ms across a transition. The M10 target (p95 under 300 ms, aim for under 50 ms) still needs the drift-meter on real playback. A host whose own playback stalls drags the room with it, because it is the clock; a later version could let the host correct towards the server schedule.

### ADR-0075: Jam client integration tests run the real Node server; headless participants use a simulated player (2026-11-26, plan 10.6, 10.8.1, 10.8.3)
**Context:** the doc asks for integration tests without mocks. C++ clients against the TypeScript server are also the only real interop check of the handshake, the schemas and the timing.
**Decision:**
- **Server:** `ytm_jam_integration_tests` starts `node src/main.ts` in `server/jam` on an ephemeral port for each test, and reads the port from the `server.listening` log line. Timers are shortened where a test needs it (failover grace 1.5 s).
- **Clients:** two or three real `JamClient`s connect over WinHTTP.
- **Skipping:** the tests skip themselves when node or `server/jam/node_modules` is missing.
- **Placement:** they carry the ctest label `jam`, are excluded from the `win-debug` preset and run with `ctest --preset win-debug-jam` (about a minute and a half).
- **Audio:** a `SimulatedJamPlayer` (engine/Public/Jam). It is a silent player with a virtual sample clock, load and seek latency, clock skew in ppm and a list of region-blocked ids. Participants in one process share one steady clock, so the spread between players is measured directly.
- **Chaos-lite:** test hooks:
  - `CrashForTest`: vanish without leaving.
  - `DropConnectionForTest(2 s)`: a network drop timed at a transition.
  - Suspending the server's threads.
- **Separate processes:** `ytm-cli jam-client` runs the same simulated player as its own process, so a host can also be killed for real.
**Consequences:** the default fast suite stays fast and needs no Node. Drift in real audio is outside these tests; that is `tools/drift-meter`'s job.

### ADR-0076: Jam UI rules: no default server, deep links prefill but never join, names are claims (2026-11-26, plan 10.7)
**Context:** the user hasn't chosen hosting yet, a Jam link can arrive from anywhere (`unrecorded://jam/...`), and participant identity is self-asserted (ADR-0063).
**Decision:**
- **No default server:** the "Jam server" setting starts empty with explanatory text, and the Jam page explains that a server is needed.
- **Links carry no server:** a share link carries only the join token, so a link can't point the client at a server the user didn't choose.
- **Deep links:** a deep link opens the Jam page with the link filled in and a note: "Join only if you know who shared it." Joining is the user's click.
- **Claims:** names, avatars and channel ids are labelled as what each person says about themselves. Avatars load only through the image provider's host allowlist.
- **Plain text:** every participant string (names, chat, track titles) renders as `Text.PlainText` with no link activation, and a test checks the Jam QML for it.
- **Kick:** the confirmation explains that a new link keeps someone out for good.
**Consequences:** until hosting is decided, everyone in a Jam must configure the same server by hand. Rotating the link also stops existing guests from reconnecting after a drop, because the server checks the join token on every hello. That is finding M10-46, for the server side.
