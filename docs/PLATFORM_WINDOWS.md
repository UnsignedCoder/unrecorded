# Windows platform integration

> **When to read this:** touching SMTC, hotkeys, the tray, taskbar, single instance and link handling, the share sheet, crash handling or the installer.

**Status:** 9.1 to 9.6 done (2026-11-26): SMTC, global hotkeys, tray and close-to-tray, taskbar toolbar and progress, single instance with link and `unrecorded://` handling, autostart, keep-awake, track-change notifications, Discord Rich Presence. 9.8 (accessibility), 9.9 (crash reports, diagnostic bundle), 9.10 and 9.11 (packaging, the per-user installer, the update check, the release workflow, version stamping, the Unrecorded brand and the data-folder rename) done the same day; clean-VM install test pending (Exit M9). 9.7 (performance budget) is still to be measured. DPAPI and WebView2 arrived in Phases 1, 3 and 5.

## Integration map

```mermaid
flowchart LR
    subgraph APP["app: WindowsIntegration (QML singleton Desktop)"]
        direction TB
        SM["SmtcSession<br/>C++/WinRT, GetForWindow"]
        HK["GlobalHotkeys<br/>RegisterHotKey"]
        TR["TrayIcon<br/>Shell_NotifyIcon"]
        TB["TaskbarButton<br/>ITaskbarList3"]
        SI["SingleInstance<br/>mutex + ACL'd pipe"]
        LR["LinkRouter<br/>strict parse + allowlist"]
        DP["DiscordPresence<br/>discord-ipc-N"]
        RG["ShellRegistration<br/>HKCU protocol + Run"]
    end
    PB["PlayerBridge<br/>changed / trackChanged / position"] --> MS["MediaSessionState<br/>(pure mapping)"]
    MS --> SM & TB & TR & DP & KA["SetThreadExecutionState<br/>ES_SYSTEM_REQUIRED while playing"]
    TC["ThumbnailCache bytes"] -->|"DecodeImage, re-encode PNG"| SM
    SM -->|"buttons, media keys, seek"| PB
    HK --> PB
    TR --> PB
    TB --> PB
    AS["AppSettings<br/>windows.* hotkeys.* discord.*"] --> HK & RG & DP & TR
    LNK["search box paste<br/>--url from a 2nd launch<br/>unrecorded:// (opt-in)"] --> SI --> LR
    LR -->|"page"| RT["Router.go"]
    LR -->|"play"| ENG["Engine::PlayRadio / PlayWatchPlaylist"]
    LR -->|"jam"| J["toast: Jam arrives in Phase 10"]
```

Code: `app/Public|Private/Platform/` (portable, unit-tested logic: `LinkRouter`, `LaunchArguments`, `HotkeyChord`, `DiscordFrame`, `MediaSessionState`, plus the coordinator `WindowsIntegration`) and `app/Public|Private/Platform/Win/` (the small Win32/WinRT classes). WinRT headers appear only in `SmtcSession.cpp`, never next to Qt headers. Everything native starts in `WindowsIntegration::Attach`, which `main()` calls once the engine is attached (ADR-0210: the window exists from the start, the shell is created right after); QML tests get a passive singleton. Routes and toasts raised before the shell's router listens (the launch link, a second launch's link, a refused link's toast) are kept in order and emitted when the shell calls `Desktop.routesReady()`.

## Single instance and links

```mermaid
sequenceDiagram
    autonumber
    participant OS as Windows shell
    participant N as New process
    participant R as Running instance
    OS->>N: "exe" --url "unrecorded://..." (or a plain second launch)
    N->>N: LaunchArguments::Parse (closed grammar, else ignore all)
    N->>N: CreateMutex Local\Unrecorded.<hash of data dir>.<SID> exists
    N->>R: connect \\.\pipe\...<SID>.<session> (SECURITY_IDENTIFICATION)
    N->>N: server is this exe, same session? AllowSetForegroundWindow(pid)
    N->>R: JSON array of the validated args
    R-->>N: 1-byte ack
    N->>N: exit (it never opened the log file)
    R->>R: DecodeForward + Parse again, show window, LinkRouter
    R->>R: route: open page, play, or "Jam arrives in Phase 10"
```

- **Names.** The mutex and pipe are per user (SID), per logon session, and per data folder (a hash of `Paths::GetDataDir()`), so a test run with its own `YTM_DESKTOP_HOME` never forwards to the everyday instance.
- **Pipe.** `FILE_FLAG_FIRST_PIPE_INSTANCE` (a squatter makes us fail rather than share), `PIPE_REJECT_REMOTE_CLIENTS`, a protected DACL for the current user only, 8 KB messages, one message per connection, then a one-byte ack so the second process exits only after delivery.
- **Grammar.** Nothing, `--autostart`, or `--url <link>` and nothing after it. Anything else (unknown flags, a flag after the link, `--url=`) makes the whole command line ignored (ADR-0048). Qt never sees any of it (`main()` passes only the program name).
- **Links.** `LinkRouter::Parse` accepts ASCII-only text up to 2048 characters with no whitespace, quotes, backslashes or control characters; `https`/`http` on `music.youtube.com`, `youtube.com`, `www.youtube.com`, `m.youtube.com`, `youtu.be` with no user info or port; `unrecorded://` with the same paths. Routes: `/watch?v=` (+ optional `list=`), `/playlist?list=`, `/browse/<MPRE|MPLA|MPAD|VL|UC|FE|MPSP...>`, `/channel/UC...`, `youtu.be/<id>`, `unrecorded://jam/<22 base64url or 32 hex>`. Ids are checked for charset and length; a repeated `v`/`list` is refused. The output is only ever a router page or an engine call: never a shell, web view or file path.
- **Paste.** Pressing Enter in the title-bar search box with a link opens it instead of searching (`Desktop.openLink`).
- **Protocol.** `unrecorded://` (the roadmap said `ytmdesktop://`; the app is now Unrecorded). Registered under `HKCU\Software\Classes\unrecorded` only when Settings > Windows > "Open unrecorded:// links" is on: `URL Protocol`, `DefaultIcon`, and `shell\open\command = "<exe>" --url "%1"`. Turning it off deletes the key; "Remove" deletes a registration made by another copy. At startup a wanted registration pointing at another exe path is rewritten; nothing is deleted behind the user's back.

## SMTC (9.1)

```mermaid
stateDiagram-v2
    [*] --> Closed: no track
    Closed --> Stopped: queue restored (idle with a track)
    Stopped --> Changing: loading / buffering
    Changing --> Playing
    Playing --> Paused
    Paused --> Playing
    Playing --> Changing: next track
    Playing --> Stopped: ended / error
```

- `SmtcSession` gets the window's controls with `ISystemMediaTransportControlsInterop::GetForWindow`, enables play, pause, next and previous, and subscribes to `ButtonPressed` and `PlaybackPositionChangeRequested` (callbacks arrive on a WinRT thread and are posted to the GUI thread).
- Metadata: `MusicProperties` title, artist, album. Artwork: the engine's `GetThumbnail` bytes (host allowlist, cache), decoded by `DecodeImage` (jpeg/png/webp only, size caps) and re-encoded as PNG, then handed over through `SHCreateMemStream` + `CreateRandomAccessStreamOverStream` (synchronous, no `.get()` on the STA). Windows never gets a URL.
- Timeline: start 0, end = duration, position pushed at most once a second and immediately after a seek or a status change.
- Media keys: Windows routes them to the SMTC session, so nothing registers them as hotkeys (ADR-0051).
- Verified in `ytm_platform_tests::SmtcPublishesThePlayersTrack`, which reads the session back through `GlobalSystemMediaTransportControlsSessionManager` (the view the flyout and lock screen use).

## Hotkeys, tray, taskbar and extras (9.2 to 9.6)

| Feature | How | Settings (default) |
|---|---|---|
| Global hotkeys | `RegisterHotKey` on a hidden window, `MOD_NOREPEAT`. Chords need Ctrl, Alt or Win (F13 to F24 may stand alone); media keys are not offered. Status per action: active, conflict (another program owns it, error 1409), invalid, off | `hotkeys.play_pause`, `.next`, `.previous`, `.like`, `.show_hide` (all empty) |
| Tray | `Shell_NotifyIcon` v4 on a hidden window (re-added on `TaskbarCreated`); click toggles the window; menu Show/Hide, Play/Pause, Next, Previous, Quit; tooltip "Title – Artist". Icon: our own mark drawn at startup | always on |
| Close to tray | The main window's close event is ignored and the window hidden; a one-time note says it is still running. Quit from the tray | `windows.close_to_tray` (off) |
| Taskbar | `ITaskbarList3::ThumbBarAddButtons` after `TaskbarButtonCreated` (re-added after Explorer restarts or the window is shown again), icons rasterised once from `skip-previous`/`play`/`pause`/`skip-next` SVGs as white HICONs; `SetProgressValue` with `TBPF_NORMAL` while playing, `TBPF_PAUSED` when paused | always on |
| Autostart | `HKCU\...\Run\Unrecorded = "<exe>" --autostart`; starts hidden in the tray with close-to-tray, else minimised | `windows.autostart` (off) |
| Keep awake | `SetThreadExecutionState(ES_CONTINUOUS \| ES_SYSTEM_REQUIRED)` only in the Playing state (not buffering, not paused); never `ES_DISPLAY_REQUIRED` | `windows.prevent_sleep` (on) |
| Track-change notification | Tray balloon (`NIF_INFO`, `NIIF_RESPECT_QUIET_TIME`), shown by Windows as a toast; only when a new track plays and the window isn't active (ADR-0047) | `windows.track_toasts` (off) |
| Discord Rich Presence | Own client over `\\.\pipe\discord-ipc-0..9` (ADR-0050): handshake opcode 0, frames opcode 1, JSON; activity type "Listening to" with the track's public metadata only: title, artist, timestamps, the album cover (https on YouTube's image hosts only) with the album on hover, a play/pause badge, and buttons "Play on YouTube Music" and "Get Unrecorded" (ADR-0233); at most one update per 4 s; retries every 15 s. Only a server signed by Discord Inc. gets anything (below) | `discord.enabled` (off), `discord.client_id` (empty: Unrecorded's own application `1576545733358915775`, with the art assets `unrecorded`, `playing`, `paused`; a user can paste their own id, which then gets the cover but not our badges) |

### Discord pipe server verification (M9-06, ADR-0143)

```mermaid
sequenceDiagram
    participant W as DiscordPresence worker
    participant P as pipe discord-ipc-N
    participant K as Windows (kernel, WinVerifyTrust)
    participant D as pipe server (Discord?)
    W->>P: CreateFileW(SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION)
    P-->>W: handle (nothing written yet)
    W->>K: GetNamedPipeServerProcessId / SessionId, ProcessIdToSessionId
    W->>K: OpenProcess(QUERY_LIMITED) + QueryFullProcessImageNameW
    W->>K: WinVerifyTrust(image, GENERIC_VERIFY_V2, no UI, cached revocation only)
    K-->>W: verdict + leaf signer O=
    alt same session, signature valid, O = "Discord Inc."
        W->>D: handshake {v:1, client_id}
        D-->>W: READY
        W->>D: SET_ACTIVITY (title, artist, timestamps)
    else anything else
        W->>P: CloseHandle (zero bytes sent)
        Note over W: log once per process (Warning), try N+1
    end
```

- **Why.** Any process of the same user can create `discord-ipc-0` before Discord does and would receive the handshake (our client id) and every track we play. Now nothing, not even the handshake, is written until the server is verified.
- **The check** (`DiscordPresence::IdentifyServer`, policy `DiscordFrame::IsTrustedServer`): the pipe's server and its process run in our logon session; the process image has a valid Authenticode signature (`WINTRUST_ACTION_GENERIC_VERIFY_V2`, `WTD_UI_NONE`, whole-chain revocation from **cached** data only with `WTD_CACHE_ONLY_URL_RETRIEVAL`, so no network; "revocation unknown" offline is accepted, "revoked" is not); and the leaf signer's organisation is exactly `Discord Inc.` (Discord, Discord PTB and Discord Canary share it). The image path never leaves the process: logs show only the file name, the verdict and the signer.
- **Cost.** One hash of the server's image per connection. A refused process (id plus start time) is remembered, so a squatter isn't re-hashed or re-logged on every 15 s retry.
- **Tests.** `DiscordServerPolicyTrustsOnlyDiscordSignedServers` (policy table, look-alike names), `DiscordPresenceRefusesAnUnverifiedServer` (a stand-in server in the unsigned test exe on a test-only pipe name: the client connects, the server reads zero bytes and sees the hang-up), `DiscordIdentifyServerReadsTheServerProcess`, and `DiscordPresenceSpeaksTheIpcProtocol`, which allow-lists its stand-in through `DiscordPresenceOptions::VerifyServer`. The options are a constructor argument only: no setting, environment variable or switch reaches them, and the app uses the defaults.
- **Not covered.** A same-user attacker can still run the real, signed `Discord.exe` with a modified `resources` folder (the Electron `app.asar` and `discord_desktop_core` aren't covered by the exe's signature), or inject into a running Discord. That attacker can already read the screen and our process; the check stops the cheap pipe squatter, not a compromised account.

## Crash handling and the diagnostic bundle (9.9)

```mermaid
flowchart LR
    subgraph CRASH["crashing thread"]
        AV["access violation<br/>stack overflow (64 KB guarantee)"] --> F["SetUnhandledExceptionFilter<br/>OnCrash"]
        AB["abort() / std::terminate<br/>pure virtual call<br/>invalid CRT parameter"] -->|"RaiseException<br/>0xE0A60001..3"| F
    end
    F -->|"StackWalk64 + dbghelp<br/>(preloaded from System32)"| R["logs/crash-&lt;time&gt;.txt<br/>version, code, frames<br/>file names only"]
    F --> WER["Windows Error Reporting<br/>(unchanged)"]
    subgraph BUNDLE["Settings > Logs > Save diagnostic bundle"]
        P["FolderDialog"] --> SB["SettingsBridge<br/>saveDiagnosticBundle<br/>(QThreadPool)"]
        SB --> DB["DiagnosticBundle::Write"]
        L["ytm.log, ytm.N.log<br/>(last 2 MB, line start)"] --> RD
        R --> RD["BundleRedactor<br/>Logger::Redact + cookies, tokens,<br/>e-mails, account, %USERPROFILE%"]
        A["versions + settings summary"] --> RD
        RD --> DB --> Z["unrecorded-diagnostics-&lt;time&gt;.zip<br/>(stored, own ZipWriter)"]
        Z --> CB["path on the clipboard + toast"]
    end
```

- **Reports, not dumps (ADR-0054).** `CrashReporter` writes `crash-<time>.txt` next to the logs: app version, exception code and its meaning, address, and the faulting thread's frames as `module!function (file:line)` with file names only. No minidump, not even a stack-only one: stack memory of the HTTP, login and stream threads holds cookie and `SAPISIDHASH` headers and tokenised URLs. WER still records the crash; a user can enable WER LocalDumps themselves.
- **What reaches the handler.** Unhandled SEH exceptions, plus C runtime failures turned into our own codes: `0xE0A60001` abort/terminate, `0xE0A60002` pure virtual call, `0xE0A60003` invalid parameter. The CRT's own abort dialog is turned off. Not covered: `__fastfail` and a crash inside the handler.
- **Crash test.** There is no crash button or switch in the app. `CrashReporterTests` re-runs the test exe as a child (`--gtest_filter=CrashReporter.CrashChild` with two environment variables), crashes it by access violation, abort, terminate and invalid parameter with error dialogs suppressed, and checks each report (code, meaning, symbolized frames, no folders).
- **Bundle (ADR-0055).** Settings > Logs > **Save diagnostic bundle** asks for a folder, writes the zip on a worker thread and copies its path to the clipboard. Contents: `README.txt`, `about.txt` (app, engine, Qt and Windows versions, build type, signed in yes/no, and a summary of every allowlisted setting and log level; free-text values such as the output device, Jam server and Discord id appear only as `<set>`/`<empty>`), `logs/` (the last 2 MB of each log, cut at a line start) and `crashes/` (the ten newest reports). Never included: settings.json, cookies.bin, caches, library and history databases.
- **Redaction on the way out.** `BundleRedactor` runs the Logger's filter again, then masks credential keys in any case and quoting (`Cookie`, `Set-Cookie`, `Authorization`, `X-Goog-Visitor-Id`, `visitorData`, `SAPISID*`, `__Secure-*`, `*_token`, `poToken`/`pot`, `datasyncId`, ...), auth schemes (`Bearer`, `SAPISIDHASH`, `SAPISID1PHASH`, `SAPISID3PHASH`), `ya29.` and `1//` token shapes, e-mail addresses, the signed-in account's name and handle (from `Engine::GetAccount()`, whole words, case-insensitive), and every path under the user profile (backslash, slash and JSON-escaped spellings, plus any `X:\Users\<name>`) as `%USERPROFILE%`. All scans are linear (`HostileInputStaysLinearAndSafe`).

## DLL loading (M9-08, ADR-0056)

- System DLLs our own code imports that aren't KnownDLLs (`dbghelp`, `dwmapi`, `bcrypt`, `crypt32`, `winhttp`, `wintrust`, `userenv`, `mfplat`, `mfreadwrite`) are `/DELAYLOAD`ed; the delay-load hook loads them with `LOAD_LIBRARY_SEARCH_SYSTEM32`. The list is `YTM_DELAYLOAD_SYSTEM_DLLS` in `engine/CMakeLists.txt` (dwmapi is on ytm_ui).
- `HardenProcess` preloads from System32 the system DLLs that Qt plugins loaded after `main()` import (dwmapi, d3d9, uxtheme, winmm, wtsapi32, mscms, uiautomationcore, ncrypt, secur32), so those imports bind to the loaded copies.
- Still resolved app-folder-first: the load-time imports of Qt6Core/Gui/Network and libcurl (M9-20). The 9.10 installer has to keep the install folder written by the installer only.
- Re-check after adding a dependency: `dumpbin /dependents` over every exe and DLL in the deployed folder, minus KnownDLLs (`HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\KnownDLLs`), API sets and files we ship.

## Features

| Feature | Detail |
|---|---|
| SMTC | Media overlay and lock screen: metadata, artwork, buttons, seek timeline |
| Global hotkeys | Media keys (through SMTC) plus configurable shortcuts |
| Tray | Show/hide, controls, quit; close-to-tray option |
| Taskbar | Thumbnail toolbar (prev/play/next) and progress on the button |
| Links | Paste a `music.youtube.com` link, protocol `unrecorded://`, Jam links (Phase 10 joins them) |
| Extras | Autostart option, prevent sleep while playing, optional Discord Rich Presence, optional track-change notifications |
| Snap Layouts | Custom title bar handles `WM_NCHITTEST` on the maximize button (see `ui/QT_UI.md`) |
| Accessibility | Full keyboard navigation, focus rings, `Accessible.name`, Windows animation and contrast settings (see `ui/QT_UI.md`, ADR-0057) |
| Crash handling | Text crash reports (no minidump, ADR-0054) plus a "Save diagnostic bundle" button with redacted logs |

## Packaging

```mermaid
flowchart LR
    B["release build<br/>YTM_RELEASE_BUILD=ON"] --> D["windeployqt<br/>+ qmlimportscanner"]
    D --> I["Inno Setup 7.1.1<br/>per-user install"]
    V["project(VERSION)"] --> B & I & GH
    I --> GH["release.yml<br/>draft GitHub Release"]
    GH -.->|"daily, notify only"| U["in-app update check"]
```

Qt is LGPL and dynamically linked; FFmpeg is an LGPL build. Notices go in About. How to build the package: `docs/BUILD.md` "Packaging and release".

### Installer (9.10.2, ADR-0086)

| What | How |
|---|---|
| Where | `%LOCALAPPDATA%\Programs\Unrecorded` (`PrivilegesRequired=lowest`: no UAC prompt, nothing machine-wide). Upgrades reuse the folder (fixed `AppId`) and close a running copy through the Restart Manager |
| Start menu | One shortcut, `Unrecorded`, with AppUserModelID `Unsignedhx.Unrecorded`. The app sets the same id at startup (`SetCurrentProcessExplicitAppUserModelID`), so the taskbar button, pinning and future WinRT toasts belong to it. No desktop icon, no Start-menu folder |
| Registered | Nothing else: no protocol, no autostart, no file types, no services. `unrecorded://` and autostart stay opt-in settings in the app |
| WebView2 | The system Evergreen runtime (ADR-0080). Setup only *warns* if none is registered; it never downloads one. A bundled Fixed Version runtime is a build option (`-WebView2RuntimeDir`). A user can also drop a Microsoft-signed Fixed Version runtime (157+) into `{app}\WebView2Runtime` themselves, e.g. on a PC whose system copy no longer updates; the uninstaller removes that folder too |
| Uninstall | Removes the app files and shortcut; removes `HKCU\Software\Classes\unrecorded` and the `Run\Unrecorded` value **only if they point at this copy**; then asks "Also delete your Unrecorded data on this PC?" (default **No**; silent uninstalls keep it) and deletes `%APPDATA%\Unrecorded` and `%LOCALAPPDATA%\Unrecorded` only on Yes. Qt's disposable shader/pipeline cache (`%LOCALAPPDATA%\unsignedhx\Unrecorded`) is always removed, and `unsignedhx` with it when empty |
| Art | Wizard images and icon from `tools/brand/make_brand.py` (100/150/200 % sizes) |
| Signing | Optional Authenticode (M9-47, ADR-0144): `package.ps1 -SignMode ...` signs every PE in dist, the uninstaller and `setup.exe`, and fails on any unsigned or invalid file. Off until there is a certificate (below): unsigned builds get a SmartScreen warning on first run, and users verify with `SHA256SUMS` or `gh attestation verify` |

Tested on the dev box: silent install into a scratch folder, `Get-StartApps` shows `Unrecorded` with AppID `Unsignedhx.Unrecorded`, imageformats only `qjpeg`/`qsvg`/`qwebp`, no PDBs; silent uninstall removed a planted `Run` value and protocol key pointing at that copy, the shortcut, the files and the uninstall entry. **Clean-VM test done by the user in Windows Sandbox (2026-11-28):** install, sign in and native playback work (after the JS sandbox fix, ADR-0222); uninstall asked about keeping data as designed; the one leftover, Qt's empty cache folder under `unsignedhx`, is now removed too.

### Code signing (M9-47, ADR-0144)

```mermaid
flowchart LR
    U["user downloads<br/>setup.exe"] --> MOTW["Mark of the Web"]
    MOTW --> SS{"SmartScreen"}
    SS -->|"unsigned"| W1["'Windows protected your PC'<br/>unknown publisher"]
    SS -->|"signed, new cert<br/>(OV or EV)"| W2["warning until the certificate<br/>or file builds reputation"]
    SS -->|"signed, known reputation"| OK["runs, publisher shown"]
    SIG["tools/package.ps1 -SignMode<br/>store | pfx | trusted-signing"] -.->|"dist PEs, uninstaller,<br/>setup.exe"| U
```

The pipeline is ready (`docs/BUILD.md` "Signing"); what is missing is a certificate, which needs the user's identity and money. Signing doesn't make the app safer by itself. It ties the files to a verified publisher, so a trojanised installer from a look-alike site can't carry our name, and it lets SmartScreen build reputation. Options as of 2026-11 (prices change: check before buying):

| Option | Cost | Who can get it | Notes |
|---|---|---|---|
| **Azure Artifact Signing** (formerly Trusted Signing; `-SignMode trusted-signing`) | Basic $9.99/month (5,000 signatures), Premium $99.99/month (100,000), then $0.005 per signature ([pricing](https://azure.microsoft.com/en-us/pricing/details/trusted-signing/)) | Organisations in the US, Canada, EU, UK, Australia, NZ, Japan, South Korea, Singapore, Switzerland, Norway and Israel; **individual developers only in the US and Canada** ([quickstart](https://learn.microsoft.com/en-us/azure/artifact-signing/quickstart)) | Needs an Azure subscription. Individuals verify with a government ID (AU10TIX plus Microsoft Entra Verified ID); the legal name on the billing account must match it. Organisations need a legal entity, business id and a domain e-mail; validation takes 1 to 30 business days. Certificates live 3 days and rotate, so the timestamp is mandatory. SignTool needs `Microsoft.ArtifactSigning.Client` (`Azure.CodeSigning.Dlib.dll`), .NET 8 and SignTool 10.0.2261.755 or newer ([SignTool setup](https://learn.microsoft.com/en-us/azure/artifact-signing/how-to-signing-integrations)) |
| **OV certificate** (`-SignMode store`) | about €69 (Certum Open Source, cloud key extra), €169 (Certum standard), $65 to $220 (SSL.com, Sectigo resellers), $400+ (DigiCert) per year ([Certum](https://shop.certum.eu/open-source-code-signing.html), [SSL.com](https://ssl.com/products/software-integrity/code-signing/ov/), [resellers](https://www.ssldragon.com/ssl-certificates/code-signing/)) | Individuals or organisations, after the CA checks identity | Since 2023-06-01 the private key must be generated and kept on a FIPS 140-2 Level 2 / CC EAL4+ token or HSM (CA/B Forum code-signing BRs; [CA/B Forum](https://cabforum.org/working-groups/code-signing/requirements/), [SSL.com](https://ssl.com/article/code-signing-key-storage-requirements-will-change-on-june-1-2023/)): a USB token or the CA's cloud signing. Since 2026-03-01 certificates last at most 460 days (ballot CSC-31; [CA/B Forum](https://cabforum.org/2025/11/17/ballot-csc-31-maximum-validity-reduction)) |
| **EV certificate** (`-SignMode store`) | about $290 (resellers) to $500+ per year | Registered organisations only | Same hardware-key rule. Since August 2024 EV no longer gets instant SmartScreen reputation: OV and EV both build it over time ([Microsoft](https://learn.microsoft.com/windows/apps/package-and-deploy/smartscreen-reputation), [DigiCert](https://knowledge.digicert.com/alerts/ev-signed-application-showing-microsoft-defender-smartscreen-warnings)). Not worth the extra cost for us |
| **SignPath Foundation** | free | Open-source projects with an OSI-approved licence (no dual licensing), a public repository and automated CI builds ([terms](https://signpath.org/terms)) | **Unrecorded doesn't qualify as is**: the repository is private and PolyForm Noncommercial is not OSI-approved. The certificate would also name SignPath Foundation as publisher, not us ([about](https://signpath.org/about)) |

Recommendation: if the user lives in the US or Canada, Artifact Signing Basic is the cheapest and simplest (no token, keys in Microsoft's HSMs, no renewal). Elsewhere, an OV certificate from a CA with cloud signing or a USB token, used through `-SignMode store` with the token's driver. Either way: never put the key or a PFX in the repo, keep the token with the user, and re-check SmartScreen with the first signed release.

### Update check (9.10.3, ADR-0081)

```mermaid
sequenceDiagram
    participant UI as Main.qml timer / Settings "Check now"
    participant B as Updates (UpdateBridge)
    participant E as Engine worker: UpdateChecker
    participant G as api.github.com (pinned)
    UI->>B: check(force)
    B->>E: Engine::CheckForUpdate
    E->>E: scheduled and last check < 24 h? skip
    E->>G: GET /repos/UnsignedCoder/unrecorded/releases/latest (HTTPS, no redirects, 256 KB)
    G-->>E: JSON
    E->>E: tag_name = v<strict semver>, not draft/prerelease, newer than this build?
    E-->>B: version + page URL rebuilt from the tag
    B-->>UI: banner "Unrecorded x.y.z is available" + View release
    UI->>UI: browser opens github.com/.../releases/tag/vx.y.z (ExternalUrlGuard)
```

- **Notify only.** Nothing is downloaded, verified or run by the app; the user installs from the browser. This rules out the updater-hijack class by construction (`docs/SECURITY.md`, M9 part 2).
- **Schedule.** `updates.check` (default **on**): 30 s after start, then every 6 h the app asks the engine, which contacts GitHub at most once per 24 h across restarts (`<Data>/update_check.json`). "Check now" in Settings > About ignores the limit. A scheduled failure is silent (logged under `LogUpdate`); "Check now" shows it.
- **What is sent.** One anonymous GET with `User-Agent: Unrecorded/<version>`, `Accept: application/vnd.github+json`: no token, no cookies, no machine data. GitHub sees the IP address.
- **What is trusted.** Only `tag_name` (must be `v` + semver, URL-safe characters), `draft`, `prerelease`. Release names, notes, `html_url` and asset URLs are ignored; the page URL is built from the tag, checked again before opening, and passes `ExternalUrlGuard`'s GitHub-repository allowlist.

**Packaging security requirements (M6, for 9.10):**
- windeployqt with the same flags as the dev build (`YTM_DEPLOY_EXCLUDES`, `docs/BUILD.md`): imageformats only `qjpeg`, `qwebp`, `qsvg`; no `qmltooling`; run the deploy test against the staged folder.
- **Never ship an absolute-path `qt.conf`.** None is needed (relocatable Qt); if one is added, it uses relative paths only.
- Every URL the app opens externally goes through `ExternalUrlGuard` (https allowlist). The 9.5 protocol handler doesn't widen it: incoming links never reach `openUrlExternally`.

## Tasks (from the plan)

- [x] 9.1 SMTC
- [x] 9.2 Global hotkeys
- [x] 9.3 Tray, close-to-tray
- [x] 9.4 Taskbar toolbar and progress
- [x] 9.5 Single instance, link and protocol handlers
- [x] 9.6 Autostart, prevent sleep, Discord Rich Presence, toasts
- [x] 9.8 Accessibility
- [x] 9.9 Crash handling and diagnostic bundle
- [x] 9.10 Packaging: windeployqt, Inno Setup, update check, release CI, version stamping (clean-VM test pending)
- [x] 9.11 Brand, animated startup, rename to Unrecorded (with the data-folder migration, ADR-0082)

**Exit M9:** clean-VM install, sign in, play, uninstall. `v1.0.0` drafted.

## Open questions / to fill in during implementation

- ~~SMTC from a Win32 app~~: answered above (GetForWindow, PNG bytes through an in-memory stream).
- ~~Hotkey conflicts~~: shown per action in Settings; media keys go through SMTC only.
- Not yet seen with real playback on the dev machine (needs the signed-in account): the taskbar thumbnail toolbar and progress, track-change toasts and keep-awake. SMTC is covered end to end by a test; the rest by code review and unit tests of the mapping.
- ~~Update check: how releases are verified before prompting~~: answered by not installing anything (ADR-0081). If an in-app installer is ever added, it needs a code-signing certificate, signer pinning, signed metadata and downgrade protection first.
- ~~DLL search-order hardening~~: our imports are fixed (above); Qt and curl load-time imports remain for the installer (M9-20).
