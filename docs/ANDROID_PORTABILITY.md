# Android portability audit

> **When to read this:** before porting any engine module, app class or dependency to Android (Phase 14), or when deciding whether a desktop feature ships on the phone. The decisions behind it are ADR-0250 to ADR-0264; the platform layer itself is `docs/PLATFORM_ANDROID.md`.

**Status:** audit done 2026-12-29 on `phase/14-android` (from `phase/09-windows` at `1d3058e`). Porting has started with the seams (14.1.1, branch `phase/14-engine-seams`); what is done is in "Port status" below. **`ytm_engine` compiles for `android-debug` (arm64-v8a, API 30) and links with no undefined symbols** (2026-12-30; BUILD.md "Android engine build and link check"); several POSIX files are still fail-closed stubs.

```mermaid
flowchart LR
    subgraph PORT["Portable as is (≈ 80 % of engine/)"]
        IT["InnerTube · parsers · mutations"]
        Q["Queue · Library · LCM"]
        L["Lyrics · LRC · LRCLIB"]
        J["Jam/Connect logic · Ed25519 · X25519"]
        H["History · Stats (SQLite)"]
        PC["PlaybackController · Player · RangeFetcher"]
    end
    subgraph SWAP["Same header, Android .cpp (Platform/Android, Platform/Posix)"]
        CR["Crypto: CNG → OpenSSL libcrypto"]
        SP["SecretProtector: DPAPI+TPM → Keystore"]
        NET["HttpClient TLS: schannel → OpenSSL + system roots"]
        FS["AtomicFile · SafeFs · Paths → POSIX + injected roots"]
        DEC["MfDecoder → own fMP4 demux + AMediaCodec"]
        OUT["miniaudio WASAPI → AAudio"]
        JS["JsSandbox: AppContainer → isolatedProcess"]
        WS["WinHttp Jam transport → curl WebSocket"]
        NM["NetworkMonitor → ConnectivityManager"]
        SE["SearchEngine folding → NDK ICU4C"]
        CRH["CrashReporter: SEH → signals"]
    end
    subgraph DROP["Dropped or deferred on Android"]
        MCP["MCP pipe server + shim"]
        DIS["Discord RPC · hotkeys · tray · taskbar"]
        MIG["Spotify migration (loopback OAuth)"]
        AS["Built-in assistant"]
        SK["QML skins (themes stay)"]
    end
```

## How the port is shaped (ADR-0251)

- **Same header, one `.cpp` per platform.** Most Windows code already sits behind a header with no Windows types in it (`JsSandbox.h`, `LoginWindow.h`, `AudioDecoder.h`, `NetworkMonitor.h`, `JamTransport.h`, `SecretProtector.h`). The Android build compiles `Private/Platform/Android/*.cpp` (JNI-facing) and `Private/Platform/Posix/*.cpp` (plain POSIX, also usable by a future Linux or macOS port) in place of `Private/Platform/Win/*.cpp`. A file with `#ifdef _WIN32` blocks in the middle of portable code (Logger, Paths, ProcessHardening, DiagnosticBundle, HttpClient) is split the same way when it has more than one such block.
- **Headers that leak Windows types are fixed first** (14.1.1): `SecretProtector.h` (`std::wstring KeyName`, `const wchar_t* Description`), `LoginWindow.h` (`std::wstring Title`, `std::wstring_view Url`), `Paths.h` (`wchar_t` folder names), `ProcessHardening.h`, `McpPipeServer.h` (`std::wstring PipeName`), `CredentialStore.h`, `Pkce.h`. `wchar_t` is 4 bytes on Android; UTF-8 `std::string` is the portable form.
- **The engine never calls Java directly from portable code.** Android services the engine needs (Keystore, connectivity, system CA roots, the jsbox binder) are reached through one C++ interface, `IAndroidHost`, implemented in the app's JNI layer and handed to `Engine::Create`. Tests swap in a fake.
- **Paths are injected.** On Android there is no `%APPDATA%` and no environment variable to read: `Paths::InitialiseRoots(Data, NoBackup, Cache)` is called from JNI with `Context.getFilesDir()`, `getNoBackupFilesDir()` and `getCacheDir()` before `Engine::Create` (layout in `PLATFORM_ANDROID.md`).
- **Compiler.** NDK r30 Clang 21 with libc++ (Qt 6.12's NDK). Needed and present in that libc++: `std::expected`, `std::format`, `std::jthread`/`std::stop_token`, `std::span`. The `/W4` rule becomes `-Wall -Wextra -Wshadow -Wconversion -Wno-sign-conversion` with no new warnings; `#pragma warning` lines need `#if defined(_MSC_VER)` guards (jsbox/Main.cpp has one).

Effort scale used below (agent-days, including tests and docs): **S** ≤ 1, **M** 2 to 5, **L** 6 to 10, **XL** more than 10.

## engine/ module by module

| Module | Windows-specific today | Android equivalent | Effort |
|---|---|---|---|
| **Core/Paths** | `SHGetKnownFolderPath` (`%APPDATA%`, `%LOCALAPPDATA%`), the `ytm-desktop` → `Unrecorded` folder migration, `YTM_DESKTOP_HOME` | `InitialiseRoots` from JNI (files, no-backup, cache). No legacy migration. Tests set roots to a temp dir under `/data/local/tmp` | S |
| **Core/Logger** | `OutputDebugStringA`, console colours | File log as today in `files/logs`. Debug builds also write to logcat (`__android_log_write`, tag `Unrecorded`) after the redaction filter; release builds write Warning and above only, because any app with `READ_LOGS` on a rooted or debug device, and `adb logcat`, can read it | S |
| **Core/ProcessHardening** | DLL search order, delay-load hook, `SetDefaultDllDirectories`, loader environment cleanup | Not applicable: app processes fork from the zygote, `LD_PRELOAD` and `LD_LIBRARY_PATH` don't reach them. The Android equivalents are manifest and packaging rules: `extractNativeLibs=false` (libraries mapped read-only from the APK), no `System.load` of a writable path (required at target 37), no dynamic code loading, `android:debuggable=false` in release. The function becomes a no-op on Android; the checks move to the APK verifier (14.10) | S |
| **Core/AtomicFile, SafeFs** | `SetFileInformationByHandle` (rename and delete-on-close), `ReplaceFileW`, `CompareStringOrdinal` (case-insensitive NTFS), reparse-point checks | POSIX: write a temp file with `O_CREAT\|O_EXCL\|O_NOFOLLOW\|O_CLOEXEC`, `fsync`, `renameat`, `fsync` the directory. `lstat` and `O_NOFOLLOW` instead of reparse checks, `openat`-relative walks. Comparisons become case-sensitive (ext4/f2fs). `FsNoThrow` keeps its contract | M |
| **Core/Settings, TaskPool, RateLimiter, EventBus, Json, SchemaValidator** | none | Portable | none |
| **Crypto/Hash, AesGcm** | CNG (`BCrypt*`) SHA-1, SHA-256, HMAC, AES-256-GCM, `BCryptGenRandom` | OpenSSL 3.5 LTS `libcrypto` (it comes in anyway as curl's TLS backend, ADR-0257): `EVP_Digest`, `EVP_MAC` (HMAC), `EVP_aes_256_gcm`, HKDF. Randomness from `getrandom(2)`. The chunked `.ytmc` format and its NIST vectors stay; the same tests run on both backends | M |
| **Crypto/Ed25519, X25519** | own code; only `BCryptGenRandom` | Own code stays (RFC 8032 / RFC 7748 vectors already in the tests); randomness from `getrandom` | S |
| **Crypto/SecretProtector** | DPAPI with app entropy, plus a TPM-wrapped AES-GCM layer (Platform Crypto Provider, RSA-OAEP), `UNRT` envelope | Android Keystore: one non-exportable AES-256-GCM key per purpose (`unrecorded.secrets.v1`), StrongBox-backed when the device has it, TEE otherwise. Envelope `UNRA`: AES-GCM under the Keystore key over the payload, AAD = header. Reached through `IAndroidHost` (JNI into `javax.crypto` with the `AndroidKeyStore` provider). No user-authentication binding (playback must start from a media button while locked). ADR-0259 | M |
| **Auth/CredentialStore, CookieJar, SapisidHash, AccountDirectory** | DPAPI through SecretProtector; CNG SHA-1 | Portable once SecretProtector and Hash are swapped. `cookies.bin` moves to `no_backup/` | S |
| **Auth/LoginWindow** (Platform/Win/LoginWindow.cpp) | WebView2 window, `CoreWebView2CookieManager`, profile folder wipe | `LoginActivity` (Kotlin, `android.webkit.WebView`) with the same navigation allowlist (`IsAllowedLoginNavigation` stays shared), cookies read from `CookieManager` for `https://music.youtube.com`, handed to the engine over JNI and never to QML. Sign-out: `CookieManager.removeAllCookies`, `WebStorage.deleteAllData`, `WebView.clearCache(true)`, then delete `app_webview/`. ADR-0258 | L |
| **Net/HttpClient** | libcurl with schannel; `WinHttpGetIEProxyConfigForCurrentUser` for the proxy | libcurl with OpenSSL 3.5. Trust: only the **system** roots, exported once per start from `KeyStore.getInstance("AndroidCAStore")` aliases that start with `system:` and passed as `CURLOPT_CAINFO_BLOB`; user-installed CAs are not trusted (the same rule Android's Network Security Config applies to targetSdk 24+). Proxy: `ConnectivityManager.getDefaultProxy()` through `IAndroidHost`. Certificate Transparency (on by default for the platform stack at target 37) doesn't cover native curl: recorded as a known gap | M |
| **Net/NetworkMonitor** (Platform/Win) | Network List Manager COM polling | `ConnectivityManager.registerDefaultNetworkCallback`: online, **metered** (`NET_CAPABILITY_NOT_METERED`), Data Saver (`getRestrictBackgroundStatus`), validated. New engine state `NetworkKind {Offline, Unmetered, Metered}` for the download and quality policies (ADR-0263) | M |
| **InnerTube** (client, bootstrap, parsers, mutations, AccountManager) | none | Portable. One open question for 14.4: the `User-Agent` must match the WebView that produced the cookies (decided there, see the risk register) | none |
| **Stream/StreamResolver, CipherSolver, StreamSource** | none (the solver talks to `JsSandbox`) | Portable | none |
| **Stream/JsSandbox** (Platform/Win/JsSandbox.cpp + `jsbox/`) | `ytm-jsbox.exe` in a capability-less AppContainer, job object (memory, CPU, one process, UI limits), stdio JSON lines | `JsBoxService`: `android:isolatedProcess="true"`, `android:process=":jsbox"`, `useAppZygote`, loading `libytm_jsbox.so` (QuickJS + the same JSON-lines loop as `jsbox/Main.cpp`). The engine sends one end of a `socketpair` to the service through a binder call and speaks the existing protocol over it. Inside: QuickJS memory limit (384 MB today, measured peak 176 MB), interrupt-handler deadline, then a seccomp-bpf filter (Chromium-style baseline: no sockets, exec, ptrace, `bpf`, `perf_event_open`, `userfaultfd`, `keyctl`; SIGSYS kills). A native watchdog thread `_exit`s on an overrun; the engine unbinds and binds a fresh instance (`bindIsolatedService` with a new instance name). `Inspect()` reports isolation (UID is isolated, seccomp mode 2, no network) for the tests. ADR-0255 | L |
| **Audio/Player, RangeFetcher, SpscRing, VariableRateResampler, PeakLimiter, Crossfade, Fft, SpectrumAnalyzer** | none | Portable (the RT callback rules hold on AAudio's callback thread too) | none |
| **Audio/MiniaudioImpl** | `MA_ENABLE_ONLY_SPECIFIC_BACKENDS` + WASAPI | `MA_ENABLE_AAUDIO` only (AAudio exists from API 26 and minSdk is 30, so OpenSL ES is never needed), `MA_NO_DECODING`, `MA_NO_ENCODING` kept. Output follows routing changes (headphones, Bluetooth) through AAudio's disconnect callback, which miniaudio turns into a reroute. **Dropped:** exclusive mode (`PlayerOptions.bExclusive`) and the output-device picker: Android routes media audio itself, and the system output switcher (media controls) is the picker. **Done (14.1.5):** `MiniaudioConfig.h` picks AAudio on `__ANDROID__` (the null backend stays, for `bNullOutput` in tests only); `bOutputDeviceChoice` is false there, so `ListOutputDevices()` is empty and Player opens an explicit AAudio context with usage media and content type music, ignoring `DeviceId` and `bExclusive`. Android 17 refuses background audio writes unless a mediaPlayback foreground service started while the app was in use is running: the Player only starts the stream after the service is up (ADR-0254) | M |
| **Audio/Mp4Validator, Mp4EditList** | none | Portable, and on Android they become the demuxer's front door | none |
| **Audio decoder** (Platform/Win/MfDecoder.cpp) | Media Foundation `IMFSourceReader` over our `IMFByteStream` | `AndroidAacDecoder`: our own MP4 sample reader (`Mp4SampleReader`, portable, desktop-tested with malformed-input and mutation tests) for the subset Mp4Validator accepts (moov/trak/stsd `mp4a`, sidx, moof/trun, and classic stts/stsc/stsz/stco files) behind the same validation gate, feeding `AMediaCodec` ("audio/mp4a-latm", ASC from `esds`). The codec runs in Android's sandboxed `media.swcodec` process and is patched through Mainline; `AMediaExtractor` (in-process, a parser CVE surface) is not used. Seek through sidx, or a header-only walk without one; 200 ms pre-roll and sample-accurate trim like MfDecoder. Float PCM when the codec offers it, else 16-bit converted. **Done (14.1.5)**: `Platform/Android/AudioDecoder.cpp`; the fixture check (`tests/android/AacDecoderDeviceCheck.cpp`) runs on the x86_64 emulator. ADR-0256 | L |
| **Playback/NativeBackend, BackendPolicy, PlaybackController, PlaybackReporter, TrackTransition** | none | Portable. `BackendPolicy` gains "fallback is foreground-only" on Android | S |
| **Playback/FallbackBackend** (Platform/Win) | Hidden WebView2 with request allowlist and an injected controller over `postMessage` | Android `WebView` in the app process, attached to the activity (a hidden WebView doesn't play reliably once the app is backgrounded, and free-tier YouTube doesn't play in the background either). Controller script injected with `WebViewCompat.addDocumentStartJavaScript`, messages through `WebViewCompat.addWebMessageListener` with the allowed-origin rule `https://music.youtube.com` only; never `addJavascriptInterface`. Request allowlist in `shouldInterceptRequest`. **Foreground-only.** ADR-0258 | L |
| **Queue, Library, Lyrics, History, Stats, LinerNotes, Model** | `SearchEngine.cpp`: `NormalizeString(NormalizationKD)` and `LCMapStringEx` for Unicode folding | utf8proc (`utf8proc_map` with `UTF8PROC_COMPAT | UTF8PROC_DECOMPOSE | UTF8PROC_CASEFOLD`), since the NDK ICU C API needs API 31 and minSdk is 30 (ADR-0260). The 50k-track benchmark (< 5 ms per query) is re-run on the reference phone. Everything else portable | S |
| **Cache/** (EncryptedFile, AudioCacheManager, OfflineDownloader, ThumbnailCache, PageCache, DetailPageCache) | `AudioCacheManager.cpp` uses DPAPI directly for `cache_key.bin` | Through SecretProtector (Keystore). Audio cache and downloads move to `no_backup/cache/audio` (not purged by the system, unlike `cacheDir`); thumbnails, page and lyrics caches to `cacheDir` (regenerable). Downloads gain the network policy: Wi-Fi only by default (ADR-0263) and run as a user-initiated data transfer job | M |
| **Jam/** (JamClient, ClockSync, DriftController, JamFollower, JamIdentity, …) | `JamIdentity.cpp`: DPAPI for `jam-key.bin`, `BCryptGenRandom` | SecretProtector (Keystore) + `getrandom`. The drift loop works as is: the Player's RateController is portable. Clock sync over mobile networks needs the existing minimum-RTT filter only | S |
| **Jam transport** (Platform/Win/WinHttpJamTransport.cpp) | WinHTTP REST and WebSocket, the served certificate's SHA-256 for the server proof (ADR-0190) | **Done (14.1.7, ADR-0275):** `CurlJamTransport` (`Private/Jam`, portable curl code; `Platform/Posix/JamTransport.cpp` returns it): REST on its own fresh curl handles (not HttpClient, so no YouTube cookie can reach it), WebSocket through curl's WebSocket API (`CURLOPT_CONNECT_ONLY = 2`, `curl_ws_send`/`curl_ws_recv`, waits in `curl_multi_poll`, `Abort` through `curl_multi_wakeup`), vcpkg `curl[websockets]`, leaf certificate from `CURLINFO_CERTINFO` → SHA-256 of the DER. Same interface, so `JamServerAuth`, `JamClient` and `ConnectClient` (reconnects, watchdogs) are unchanged | M |
| **Connect/** | `ConnectClient`, `ConnectCrypto`, `ConnectGroupStore`, `ConnectPairing`: DPAPI and `BCryptGenRandom`, `SecureZeroMemory` | SecretProtector + `getrandom` + `explicit_bzero`. The phone now **plays** (not only the PWA remote): `EngineConnectPlayer` works as is | S |
| **Update/UpdateChecker** | none (curl) | Portable. Sideload build: notify-only check against GitHub Releases as today (opens the release page). Play build: compiled out (Play policy forbids self-update channels) | S |
| **Diagnostics/** (DiagnosticBundle, BundleRedactor, ZipWriter) | `DiagnosticBundle.cpp`: Windows version query, `%USERPROFILE%` redaction | Android version and device model (not serial or IDs). The redactor also masks `/data/user/<n>/<package>` and `/storage/emulated/<n>`. The zip is written to `cacheDir/share/` with a generated name and handed to the share sheet through our `FileProvider` (or saved with `ACTION_CREATE_DOCUMENT`) | S |
| **Core/CrashReporter** (Platform/Win) | SEH filter, `StackWalk64`, dbghelp, text reports, no minidumps (ADR-0054) | `sigaction` for SIGSEGV/SIGBUS/SIGILL/SIGFPE/SIGABRT on a `sigaltstack`, frames from `_Unwind_Backtrace` + `dladdr`, written async-signal-safely as `crash-<time>.txt` (module + offset, symbolised offline with the release's `.sym` zip). No tombstone is ever bundled: tombstones hold register and stack memory, which holds cookies, the same reason ADR-0054 refused minidumps. At the next start `ActivityManager.getHistoricalProcessExitReasons` adds the exit reason (crash, ANR, low memory) to the log | M |
| **Mcp/** (McpServer, McpService, ConsentGate, ToolRegistry, MusicTools, …) and `mcp-shim/` | Named pipe server with DACL and signer checks; the shim | **Dropped on Android.** There is no local MCP client on a phone, and the Android equivalent of a named pipe (a localhost or abstract socket) is reachable by every app on the device; `ProcessIdentity` has no counterpart. The portable core (ToolRegistry, ConsentGate) stays compiled for the tests only. ADR-0262 | none |
| **Assistant/** | `ApiKeyStore` through SecretProtector | **Deferred** (portable once SecretProtector is swapped; the UI and the key-entry flow are the work). ADR-0262 | M (later) |
| **Migration/** | `OAuthLoopback` (Winsock 127.0.0.1 listener), PKCE randomness | **Deferred**: migration is a one-time job and two-way sync is a desktop-resident service; on a phone the loopback redirect would need Custom Tabs plus a redirect scheme. ADR-0262 | L (later) |
| **DevTools/FixtureScrubber** | none | Host tool only | none |

## jsbox/, cli/, mcp-shim/, tests/

| Item | Android | Effort |
|---|---|---|
| `jsbox/Main.cpp` | Its loop becomes `RunJsBoxLoop(int Fd)` shared by `ytm-jsbox.exe` (stdio) and `libytm_jsbox.so` (socket); the `#pragma warning` lines get MSVC guards | S |
| `cli/` (`ytm-cli`) | Stays a desktop/host tool. Cross-compiled for `x86_64` only as a test driver (`adb push` + `adb shell`), never shipped | S |
| `mcp-shim/` | Not built for Android | none |
| `tests/engine` (GoogleTest) | Cross-compiled for x86_64 and arm64; `ctest` runs them on the emulator or a device through `CMAKE_CROSSCOMPILING_EMULATOR` = `tools/android/adb-run.ps1` (push, run under `/data/local/tmp/ytm-tests/p<pid>`, pull results). `TestHomeGuard` uses the injected temp root. Live tests stay off | M |
| `tests/app`, `tests/qml` | Qt Quick Test and QtTest run inside an instrumentation APK on the emulator (`androidtestrunner`) | M |

## app/ (Qt) Windows pieces

| Piece | Android equivalent | Effort |
|---|---|---|
| `WindowsIntegration` + `SmtcSession` | `MediaSessionService` (Media3) fed by the same pure `MediaSessionState` mapping; notification, lock screen, Bluetooth and headset buttons come from the session (ADR-0254) | L |
| `GlobalHotkeys`, `TrayIcon`, `TaskbarButton`, `MessageWindow` | Dropped (media session, notification and the quick-settings media controls cover them) | none |
| `SingleInstance` + `LaunchArguments` | `launchMode="singleTask"` on the one Qt activity, `onNewIntent` → `LinkRouter`. No pipe | S |
| `ShellRegistration` (protocol, autostart) | `unrecorded://` intent filter in the manifest (always on, routed through `LinkRouter`'s allowlist), `ACTION_SEND` `text/plain` share target for YouTube Music links; no autostart (Android 15 forbids starting a mediaPlayback service from `BOOT_COMPLETED`) | S |
| `DiscordPresence` | Dropped (no IPC to Discord on Android) | none |
| `WindowChrome` (frameless, Snap Layouts) | Dropped; edge-to-edge with `SafeArea` instead | none |
| `ShareCardRenderer` share sheet (WinRT `IDataTransferManagerInterop`) | `Intent.ACTION_SEND` with a `FileProvider` URI to a PNG in `cacheDir/share/` (random name, deleted after 10 minutes), or `MediaStore` save to Pictures/Unrecorded (no permission needed from API 29) | S |
| `ExternalUrlGuard` (HKCR scheme enumeration, `QDesktopServices` handler) | Same allowlist; Android has no registry to enumerate: the handler covers every scheme because Qt's `openUrlExternally` on Android goes through one `ACTION_VIEW` path, guarded before it | S |
| `SystemAccessibility` (Windows animation and contrast settings) | `Settings.Global.ANIMATOR_DURATION_SCALE` (0 = animations off), `AccessibilityManager` (TalkBack on, high-contrast text), font scale from `Configuration.fontScale` | S |
| `UiStallWatchdog` (`RtlVirtualUnwind`) | Heartbeat stays; stack sampling dropped (Android's ANR traces plus `ApplicationExitInfo` cover it) | S |
| `Main.cpp` `HardenProcess`, single-instance, Windows startup | Thin `main()` for Qt; engine lifetime moves to `EngineHost` (ADR-0253) | M |
| `qml/` | Desktop QML stays for desktop. Mobile gets its own shell and pages (`app/qml/mobile/`), reusing the design tokens, models and bridges (`docs/ui/MOBILE_UX.md`) | XL |

## third_party, ports and vcpkg

| Dependency | Android status | Action |
|---|---|---|
| curl 8.24.0 (`ssl`, `http2`, `brotli`, `websockets`) | Builds for `arm64-android`; on Android `ssl` means OpenSSL | **Done:** `websockets` gated and on for every triplet (DEPENDENCIES.md "Audit 2026-12-30: curl[websockets]", ADR-0275) |
| **OpenSSL 3.5 LTS** | **New dependency** (curl's TLS backend; Android's BoringSSL is not exposed to NDK apps) | Full dependency gate in 14.1 (pin, CVEs, provenance), `no-legacy`, `no-engine`, `no-comp`, no shared `openssl` CLI shipped |
| nghttp2, zlib, brotli | Build unchanged | Re-check pins for the Android triplet |
| nlohmann-json, valijson | Header-only | none |
| sqlite3 3.54.1 (`omit-load-extension`) | Builds; same hardened flags | none |
| miniaudio 0.11.26 | AAudio backend in the same single header | Compile flags only (`MiniaudioConfig.h`, 14.1.5) |
| quickjs-ng (vendored `ports/quickjs-ng`) | Builds with Clang; goes into `libytm_jsbox.so` only | Port overlay check for the android triplet |
| yt-dlp-ejs 0.8.0 (`third_party/yt-dlp-ejs`) | Pure JS, hash-pinned | none |
| webview2, wil | Windows only (`"platform": "windows"` already) | Mark `wil` the same way if it isn't |
| gtest | Builds | none |
| Qt 6.12.1 (qtbase, qtdeclarative, qtsvg, qtimageformats, qtshadertools) | Qt 6.12 supports Android 9 to 17 (API 28 to 37), NDK r30, AGP 9.2.1, Gradle 9.5.1, JDK 21, 16 KB pages since 6.10 | Built from source by 14.0. **Note for 14.0:** Qt's docs state that building Qt for Android from source on a Windows host needs the MinGW-w64 13.1 toolchain plus a host Qt (`-qt-host-path`), not MSVC ([android-building](https://doc.qt.io/qt-6/android-building.html)) |
| **AndroidX Media3** 1.11.x (`media3-session`, `media3-common`) | **New dependency** (Java, Maven Google) | Gate in 14.3 |
| **androidx.webkit** 1.18.x | **New dependency** (`addWebMessageListener`, `addDocumentStartJavaScript`) | Gate in 14.4 |
| androidx.core (for `NotificationCompat`, `ContextCompat`) | Pulled in by Media3 | Gate with Media3 |
| Gradle wrapper, AGP, Kotlin | **New build tools** | Gate in 14.0 (wrapper SHA-256 pinned, `distributionSha256Sum`), dependency verification (`gradle/verification-metadata.xml`) |

## Features dropped or deferred on Android (ADR-0262)

| Feature | Decision | Why |
|---|---|---|
| MCP server, pairing, `unrecorded-mcp` shim | **Dropped** | No local MCP clients on phones; any local socket is reachable by every app; the pipe's DACL and signer checks have no equivalent |
| Built-in AI assistant | **Deferred** (after M14) | Portable engine, but the key-entry, consent and chat UI is a mobile project of its own; not core to listening |
| Liner Notes | **Kept without the AI narrative** | Local stats cards share well from a phone (9:16 story export exists) |
| Spotify migration and two-way sync | **Deferred** | One-time job, done on the desktop; the loopback OAuth needs a different redirect on Android; the sync is a resident service |
| QML skins (tier 2) | **Deferred** | Skins are code; importing QML from shared storage on a phone widens the attack surface for little gain, and the overridable components (`Sidebar`, `PlayerBar`) don't exist on mobile. Themes (tier 1, data only) are kept |
| Visualizer background | **Deferred** (opt-in later, never on battery saver) | GPU shaders every frame cost battery; the cover backdrop is the default |
| Exclusive mode, output-device picker | **Dropped** | Android routes media audio; the system output switcher is the picker |
| Mini player window, tray, taskbar, hotkeys, Discord, autostart, Snap Layouts, keep-awake API | **Dropped** | Replaced by the docked mini player, the media notification and lock screen, and wake locks held only while playing |
| History backfill from YouTube | **Kept** (user-triggered) | Same request budget; `listening.db` is per device |
| Fallback player for non-Premium accounts | **Kept, foreground only** | Ads intact (ADR-0008) and no background play, like YouTube's own free tier |
| Drift meter, load and chaos tools, `ytm-cli` | Host tools only | Not shipped |

## Totals

Roughly 80 % of `engine/` (by file) needs no change. The platform work is about **25 engine files** plus the new JNI/Kotlin layer and the mobile QML. The rough split by phase is in `docs/ROADMAP.md` "Phase 14".

## Port status

Updated with each 14.1 step. "Posix" means a real POSIX implementation in `engine/Private/Platform/Posix/`, compiled for Android by `tools/android/check-posix.cmake` (BUILD.md) but not yet run on a device; "stub" means the Android/POSIX file exists and returns a clear error or does nothing on purpose.

| Module | Windows | Posix / Android | Notes |
|---|---|---|---|
| Core/SafeFs | `Platform/Win/SafeFs.cpp` (unchanged rules) | **Posix**: `openat` walk from the trusted root with `O_NOFOLLOW\|O_DIRECTORY`, `O_CREAT\|O_EXCL\|O_NOFOLLOW\|O_CLOEXEC` files at 0600, `renameat` after a (dev, inode) check then `fsync` of the folder, `RemoveTree` with `fdopendir`/`unlinkat` | Handle API is portable (`UniqueFileHandle`, `FileAccess`, `WriteAll`, `Flush`, `RenameHandle`, `DeleteOpenFile`). Names compare case-insensitively on Windows (`CompareStringOrdinal`, NTFS), byte for byte on POSIX |
| Core/AtomicFile | portable | portable | No Windows calls left: temp file, `Flush`, `RenameHandle` through SafeFs |
| Core/Logger | `Platform/Win/LogSink.cpp` (console colours, `OutputDebugStringA`) | **Posix** (stdout) and **Android** (`__android_log_write`, tag `Unrecorded`, Warning and up in release) | The file log is portable (`SafeFs::CreateNewFile(..., AppendShared)`) |
| Core/Paths | `Platform/Win/Paths.cpp` (known folders, `YTM_DESKTOP_HOME` checks) | **Posix**: the override only; without it, an error asking for `InitialiseRoots` | `InitialiseRoots(Data, NoBackup, Cache)`, `GetNoBackupDir`, `GetAudioCacheDir`; secrets and the audio cache use them, so Android gets `no_backup/` with no further change. Since 14.1 follow-ups the assistant's sealed API keys (`assistant/`) and the MCP pairing file are there too (`EngineLayout.SecretFilesLiveUnderTheNoBackupRoot`) |
| Core/ProcessHardening | `Platform/Win/ProcessHardening.cpp` (delay-load hook, DLL order, loader environment) | **no-op by design** (14.1.8): logs one Info line; the app sandbox and the isolated jsbox (ADR-0255) take its place | UTF-8 API; the loader-variable match is portable |
| Crypto/SecretProtector | moved to `Platform/Win/SecretProtector.cpp` (DPAPI + TPM, `UNRT` format unchanged) | none yet: Keystore through `IAndroidHost`, with the JNI host (14.2.2) | Header is UTF-8 (`std::string KeyName`, `std::string_view Description`); key names stay ASCII and are still stored as UTF-16 in the envelope |
| Auth/LoginWindow | `Platform/Win/LoginWindow.cpp` | none yet (`LoginActivity`, 14.2) | UTF-8 header (`std::string Title`); `IsAllowedLoginNavigation(std::string_view)` moved to the portable `Private/Auth/LoginPolicy.cpp` so the Android WebView uses the same list |
| Playback/FallbackProtocol | portable | portable | `IsAllowedRequest`, `IsAllowedNavigation` and `ControllerScript` are UTF-8 (`Private/Core/UrlHost.h`, ASCII-only lower-casing: a non-ASCII host is refused, never folded) |
| Mcp (pipe transport) | `McpPipeServer`, `ProcessIdentity`, `McpService` (Windows only) | compiled out (ADR-0262, 14.1.8): the server, music tools, pairing store and client config are in `YTM_ENGINE_DESKTOP_ONLY_SOURCES`; the core the assistant shares (ToolRegistry, ConsentGate, OutputSanitizer) stays; the shim builds only on Windows | `McpPipeServer.h` and `McpService.h` are UTF-8; `ProcessIdentity.h`, `WebView2Runtime.h` and the wide half of the shim contract (`ShimPipe.h`) moved to `engine/Public/Platform/Win/` (ADR-0265). `PortableHeadersTests` keeps every other public header free of Windows types |
| Net/NetworkMonitor | `Platform/Win/NetworkMonitor.cpp` (`QueryOnline` through the Network List Manager); the poll loop is portable | **Posix**: `QueryOnline` reports online (no portable probe). **Android**: no polling; host-driven from `IAndroidHost::SetNetworkListener` | `Engine::Create(Options, Host)` (API v21) picks the mode. Metered and Data Saver reach the host struct but feed nothing yet (ADR-0263, 14.3) |
| Api/IAndroidHost | not used (null host) | declared only; the JNI `AndroidHost` is 14.2.2 | `engine/Public/Api/IAndroidHost.h`: Keystore seal/open/delete, network state and listener, proxy, system CA roots, jsbox attach/detach, exit reasons. `tests/engine/Api/FakeAndroidHost.h` (in-memory, not cryptography) for host-side tests; both are in the NDK compile check |
| Crypto/SecureMemory (new) | `Platform/Win/SecureMemory.cpp`: `SecureZeroMemory`, `BCryptGenRandom` | **Posix**: volatile stores plus a compiler barrier (bionic's `explicit_bzero` is API 34), `getrandom(2)` retried on `EINTR` | Replaces `SecureZeroMemory` in CredentialStore, AudioCacheManager, ConnectClient, ConnectGroupStore, ConnectPairing, JamIdentity, ApiKeyStore and Pkce, and `BCryptGenRandom` in Pkce and JamIdentity; those files no longer include `windows.h` except JamIdentity (DPAPI, 14.1.2). `AesGcm::RandomBytes` still uses BCrypt with the rest of AesGcm (OpenSSL, 14.1.2) |
| Core/LocalTime (new) | `Platform/Win/LocalTime.cpp`: `std::chrono::current_zone()` | **Posix**: `localtime_r` and `tm_gmtoff` (the NDK's libc++ has no time zone database) | `UtcOffsetMinutes`, `LocalDay`; replaces `current_zone` in InnerTubeClient (the `utcOffsetMinutes` context field), HistoryRecorder and StatsService |
| Crypto/Hash | `Platform/Win/Hash.cpp` (CNG) | **Posix**: OpenSSL libcrypto (`EVP_Digest`, `HMAC`) | HKDF, hex and the string overloads moved to the portable `Private/Crypto/Hash.cpp`. **One known-answer suite for both backends** (`tests/engine/Crypto/CryptoVectors.cpp`: FIPS 180 SHA-1/256/512, RFC 4231 HMAC, RFC 5869 HKDF with its length limits, GCM-spec AES-256 cases 13 to 16 and a flipped tag) runs against CNG in `ytm_engine_tests` and against libcrypto 3.5.10, built with the Android Configure options, in `tools/android/check-crypto-posix.ps1` (BUILD.md); there it also cross-checks our HKDF against OpenSSL's `EVP_KDF` HKDF. On the device with 14.1.9 |
| Crypto/AesGcm | `Platform/Win/AesGcm.cpp` (CNG, unchanged) | **Posix**: libcrypto EVP AES-256-GCM, a context per call, int-sized pieces | Same ciphertext‖tag contract; `RandomBytes` through `SecureMemory::Random`. Same vector suite as Hash. Its GCM case 13 with a flipped tag found a CNG bug: `Open` of a tag-only message passed a null output buffer, which makes `BCryptDecrypt` answer a size query without checking the tag. Fixed 2026-12-30 |
| Crypto/Ed25519, X25519, Connect/ConnectCrypto | portable | portable | Wipes and randomness through SecureMemory; no `windows.h` left |
| Crypto/SecretProtector (POSIX) | (above) | **stub**: every Protect/Unprotect fails with CryptoError until the Keystore lands (14.2.2), so nothing is ever written unprotected | Jam/JamIdentity now protects `jam-key.bin` through `SecretProtector` with the TPM layer off, which on Windows writes and reads the same bare DPAPI blob as before |
| Library/SearchEngine | `Platform/Win/SearchNormalise.cpp` (`NormalizeString` NFKD, marks dropped, `LCMapStringEx`) | **Posix**: `Private/Library/Utf8procFold.cpp` over utf8proc 2.12.0 (14.1.4): NFKD, the same combining-mark ranges dropped, simple lowercase per code point | minSdk 30 rules out the NDK ICU API (ADR-0260). `SearchFoldParity` (Windows tests) folds the search corpus and every assigned code point both ways; `ytm_search_utf8proc_tests` reruns the search tests with the utf8proc fold (PERFORMANCE.md) |
| Playback/PlaybackController, Library/LibrarySyncScheduler | portable | portable | Clang rejects a nested struct with default member initialisers as a default argument inside its class: `BeginLoad`/`LoadAndPlay` take `LoadOptions` explicitly, `LibrarySyncScheduler` has a two-argument constructor |
| Audio decoder (`CreatePlatformDecoder`, was `CreateMediaFoundationDecoder`) | `Platform/Win/MfDecoder.cpp` | **Android**: `Platform/Android/AudioDecoder.cpp`, `AndroidAacDecoder` (Mp4SampleReader into AMediaCodec, links `mediandk`). **Posix** (Linux): still the stub, DecodeError per track | 14.1.5 (ADR-0256). The reader is portable (`Audio/Mp4SampleReader.cpp`), so a Linux decoder would only need the codec half |
| Stream/JsSandbox, Playback/FallbackBackend, Auth/LoginWindow (`RunInteractiveLogin`), Migration/OAuthLoopback | Windows files listed in `PlatformSources.cmake` | **stubs** that fail closed (no JavaScript, WebView, window or listener) | jsbox 14.1.6, LoginActivity and the WebView fallback 14.2; OAuthLoopback stays desktop-only (ADR-0262). `OAuthLoopbackListener::ParseRequestLine` moved to the portable `Private/Migration/OAuthLoopbackParse.cpp` |
| Migration (Spotify import, two-way sync) | portable, desktop builds | **compiled out** (14.1.8, ADR-0262): `Platform/Android/MigrationService.cpp` keeps `Engine::Migration()` and refuses every command with InvalidState | MigrationTypes and TrackMatcher stay (match keys). Discord's IPC client was already Windows-only (`app/Private/Platform/Win/DiscordPresence.cpp`) |
| Net/HttpClient proxy (`SystemProxy`, new) | `Platform/Win/SystemProxy.cpp`: WinINet setting through `WinHttpGetIEProxyConfigForCurrentUser`, read once per process | **Posix**: the host's proxy. `Engine::Create` passes `IAndroidHost::DefaultProxy()` to `SystemProxy::SetHost`, and again on every network change; PAC-only means direct (logged once) | `HttpClient` asks `SystemProxy::Current()` per transfer, so a pooled handle follows the network. Host and exclusions go through the same `ProxyBypassToNoProxy` rules; a host that isn't a bare name or address is refused |
| Diagnostics/DiagnosticBundle | `Platform/Win/OperatingSystem.cpp` (`RtlGetVersion`) | **Android**: `Platform/Android/OperatingSystem.cpp`, release, API level, manufacturer and model (no serial or build fingerprint); **Posix**: `uname` | The bundle's timestamp goes through `LocalTime` (no `localtime_s`/`localtime_r`). BundleRedactor also masks `/data/user/<n>/<package>` and `/data/data/<package>` (`<app-data>`) and `/storage/emulated/<n>` (`<shared-storage>`). Writing to `cacheDir/share/` and the share sheet are 14.2 |
| Jam/Connect transport (`CreateJamTransport`) | `Platform/Win/WinHttpJamTransport.cpp` (unchanged; the app keeps WinHTTP) | **Posix**: the curl WebSocket transport (`Private/Jam/CurlJamTransport.cpp`, ADR-0275), also compiled on Windows for the tests | `JamTransportConformanceTests` runs one suite against WinHTTP and curl on the desktop (local Node server on 127.0.0.1, its own CA per run; the leaf-hash test is curl-only because WinHTTP takes no private CA). Trust is curl's default store until 14.1.3 passes the Android system roots in `CurlJamTransportOptions::CaBundlePem`; a proxy for remote servers comes with the Android host. Still to do: the Jam client's integration tests from the emulator against a server on the host (14.1.9; `adb reverse tcp:<port> tcp:<port>` so the server is 127.0.0.1 in the emulator too, since plain ws is loopback-only) |
