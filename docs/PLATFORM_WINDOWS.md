# Windows platform integration

> **When to read this:** touching SMTC, hotkeys, the tray, taskbar, single instance and link handling, the share sheet, crash handling or the installer.

**Status:** Planned (Phase 9). DPAPI and WebView2 pieces arrive earlier (Phases 1, 3 and 5); the share sheet in Phase 8.

## Integration map

```mermaid
flowchart LR
    subgraph ENG["engine/*/Platform interfaces"]
        DP["DPAPI<br/>cookies.bin, cache key"]
        WV["WebView2<br/>login + fallback"]
        SM["SMTC"]
        SH["share sheet<br/>IDataTransferManagerInterop"]
    end
    subgraph APP["app/src/platform"]
        TR["tray<br/>show/hide, controls, quit"]
        HK["global hotkeys<br/>media keys + custom"]
        TB["taskbar<br/>thumbnail toolbar + progress"]
        SI["single instance<br/>+ link handler"]
    end
    PL["Player events"] --> SM & TB & TR
    SM -->|"buttons, seek"| CMD["EngineApi commands"]
    HK --> CMD
    TR --> CMD
    TB --> CMD
    LNK["music.youtube.com link<br/>ytmdesktop:// · jam link"] --> SI --> CMD
```

## Single instance and links

```mermaid
sequenceDiagram
    autonumber
    participant OS as Windows
    participant N as New process
    participant R as Running instance
    OS->>N: launch with ytmdesktop:// or jam link
    N->>R: forward args to the running instance
    N->>N: exit
    R->>R: route: open page, play, or join Jam
```

## Features

| Feature | Detail |
|---|---|
| SMTC | Media overlay and lock screen: metadata, artwork, buttons, seek timeline |
| Global hotkeys | Media keys plus configurable shortcuts |
| Tray | Show/hide, controls, quit; close-to-tray option |
| Taskbar | Thumbnail toolbar (prev/play/next) and progress on the button |
| Links | Paste a `music.youtube.com` link, protocol `ytmdesktop://`, jam links |
| Extras | Autostart option, prevent sleep while playing, optional Discord Rich Presence, optional track-change toasts |
| Snap Layouts | Custom title bar handles `WM_NCHITTEST` on the maximize button (see `ui/QT_UI.md`) |
| Accessibility | Full keyboard navigation, focus rings, `Accessible.name` |
| Crash handling | Minidumps plus a "copy diagnostic bundle" button with redacted logs |

## Packaging

```mermaid
flowchart LR
    B["release build"] --> D["windeployqt<br/>+ qmlimportscanner"]
    D --> I["Inno Setup<br/>per-user install"]
    I --> V["version stamping"]
    V --> GH["GitHub Release<br/>CI workflow"]
    GH -.-> U["in-app update check"]
```

Qt is LGPL and dynamically linked; FFmpeg is an LGPL build. Notices go in About.

**Packaging security requirements (M6, for 9.10):**
- windeployqt with the same flags as the dev build (`YTM_DEPLOY_EXCLUDES`, `docs/BUILD.md`): imageformats only `qjpeg`, `qwebp`, `qsvg`; no `qmltooling`; run the deploy test against the staged folder.
- **Never ship an absolute-path `qt.conf`.** None is needed (relocatable Qt); if one is added, it uses relative paths only.
- Every URL the app opens externally goes through `ExternalUrlGuard` (https allowlist). The 9.5 protocol handler must not widen it.

## Tasks (from the plan)

- [ ] 9.1 SMTC
- [ ] 9.2 Global hotkeys
- [ ] 9.3 Tray, close-to-tray
- [ ] 9.4 Taskbar toolbar and progress
- [ ] 9.5 Single instance, link and protocol handlers
- [ ] 9.6 Autostart, prevent sleep, Discord Rich Presence, toasts
- [ ] 9.8 Accessibility
- [ ] 9.9 Crash handling and diagnostic bundle
- [ ] 9.10 Packaging: windeployqt, Inno Setup, update check, release CI, version stamping

**Exit M9:** clean-VM install, sign in, play, uninstall. `v1.0.0` drafted.

## Open questions / to fill in during implementation

- SMTC from a Win32 app: `ISystemMediaTransportControlsInterop` setup and artwork stream source.
- Hotkey conflicts with other media apps.
- Update check: how releases are verified before prompting (signature, HTTPS pinning) to avoid update-channel hijacking.
- DLL search-order hardening for the installed app.
