# Build

> **When to read this:** setting up a machine, adding a dependency, changing CMake or presets, or when the build breaks.

```mermaid
flowchart LR
    DS["tools/dev-shell.ps1<br/>vcvars64 + CMake/Ninja<br/>VCPKG_ROOT, QT_ROOT"] --> CFG["cmake --preset win-debug"]
    VC[("C:\dev\vcpkg<br/>pinned commit 2ab92b4e")] -->|"manifest: vcpkg.json"| CFG
    QT[("C:\dev\Qt\6.12.1\msvc2022_64<br/>built by tools/build-qt.ps1")] -->|CMAKE_PREFIX_PATH| CFG
    CFG --> B["cmake --build"]
    B --> E["ytm_engine.lib"]
    B --> C["ytm-cli.exe"]
    B --> T["ytm_engine_tests.exe → ctest"]
    B --> A["ytm-desktop.exe (Qt)"]
```

## Toolchain (Windows)

| Tool | Version | Source | Notes |
|---|---|---|---|
| MSVC | 14.51 (VS Build Tools 2026) | Visual Studio Installer | C++ workload + Windows SDK 10.0.26100 |
| CMake / Ninja | 4.3.1 / 1.13.2 | bundled with VS (or CLion) | `dev-shell.ps1` puts them on PATH |
| vcpkg | commit `2ab92b4e3e752f1f9d4bf4385f840c52d211e1ef`, tool 2026-10-29 | `git clone https://github.com/microsoft/vcpkg C:\dev\vcpkg` | Pinned and audited (`docs/DEPENDENCIES.md`). Verify `vcpkg.exe` with `Get-AuthenticodeSignature`: it must say Valid, Microsoft Corporation |
| Qt | 6.12.1 LTS | `tools/build-qt.ps1` (source build, SHA-256 verified) | Modules: qtbase, qtshadertools, qtsvg, qtimageformats, qtdeclarative |

> Visual Studio ships its own vcpkg, and `vcvars` points `VCPKG_ROOT` at it. `dev-shell.ps1` overrides that with the pinned clone (relocatable via `YTM_VCPKG_ROOT`).

## First-time setup

```powershell
git clone https://github.com/microsoft/vcpkg C:\dev\vcpkg
git -C C:\dev\vcpkg checkout 2ab92b4e3e752f1f9d4bf4385f840c52d211e1ef
C:\dev\vcpkg\bootstrap-vcpkg.bat -disableMetrics
Get-AuthenticodeSignature C:\dev\vcpkg\vcpkg.exe        # Valid / Microsoft Corporation

powershell -ExecutionPolicy Bypass -File tools\build-qt.ps1   # 1–2 hours, ~15 GB scratch
```

**WebView2 runtime.** Sign-in and the fallback player need WebView2 157.0.4341.46 or newer. If the machine's Edge updater is broken, download Microsoft's Fixed Version runtime CAB and run `.\tools\webview2-fixed.ps1 -Cab <path to the CAB>` after the first build. It verifies Microsoft's signature on the CAB and on every binary, extracts it into `local\webview2-fixed\`, and links it as `WebView2Runtime` next to the app, CLI and test executables (ADR-0034). Re-run it without `-Cab` after deleting a build folder.

## Everyday

```powershell
. .\tools\dev-shell.ps1
cmake --preset win-debug
cmake --build --preset win-debug
ctest --preset win-debug
```

- Release: `win-release` (RelWithDebInfo).
- The app target is skipped with a message if Qt 6.12+ isn't found, so engine, CLI and test work never needs Qt.
- Build output goes to `build/<preset>/` (gitignored).

## Adding a dependency

1. Go through the **security gate** first ([`CONTRIBUTING.md`](../CONTRIBUTING.md) rule 2): check CVEs and provenance, and record the result in `docs/DEPENDENCIES.md`.
2. Add it to `vcpkg.json` (versions come from `builtin-baseline`; use `overrides` only to pin past the baseline).
3. Use `find_package(... CONFIG REQUIRED)` in the relevant `CMakeLists.txt`. Link PRIVATE unless it appears in a public header.
4. Never vendor code without recording the exact commit and hash in `DEPENDENCIES.md`.

## Gotchas

- **No UTF-8 BOMs** (`.editorconfig`). A BOM at the start of a `.qml` file silently breaks its first `import`: qmlcachegen then can't resolve QtQml types, and loading fails with the misleading "Component is not a type". Windows PowerShell 5's `Set-Content -Encoding utf8` writes a BOM; use `[IO.File]::WriteAllText(path, text, (New-Object Text.UTF8Encoding $false))`.
- **Run `cmake --build --preset win-debug --target ytm_ui_qmllint`** after QML changes: it catches id/property shadowing (`router: router` binds a property to itself) before runtime.
- **Stale QML build output shadows the module.** The app folder is on the QML import path, so a leftover `qmldir`/`qml/*.qml` there (from an older module layout) overrides the compiled module and fails with odd errors ("Component is not a type", "Qt was a singleton at compile time"). The module now builds into `app/YtmDesktop/`; after layout changes, delete stale `qmldir`/`*.qmltypes`/`qml/*.qml` next to the exe (windeployqt's `qml/QtQml`, `qml/QtQuick` stay).
- **Win32 macros** (`IsMaximized`, `CreateWindow`, `GetObject`, ...) rename methods with the same name once `windows.h` is included. Pick names that don't collide.

- **The app runs self-contained, never from PATH.** A post-build `windeployqt` step copies the needed Qt DLLs, plugins and QML modules next to `ytm-desktop.exe`, exactly like the installer will. `HardenProcess()` removes PATH and the CWD from DLL search, so a dev run that relied on Qt's `bin` being on PATH fails with "Cannot load library …qtquick2plugind.dll". That's the hardening working as intended.
- **Deployed Qt plugins are an allowlist (M6).** windeployqt runs with `--exclude-plugins qgif,qico,qtga,qtiff,qwbmp,qicns,qpdf --skip-plugin-types qmltooling` (`YTM_DEPLOY_EXCLUDES` in `app/CMakeLists.txt`): image decoders ship only as `qjpeg`, `qwebp` and `qsvg` (our icons), png is built into QtGui, and no QML debugger/profiler plugins. windeployqt never deletes, so a post-build step removes those files if an older build left them. `DeployedRuntimeHasNoRiskyPluginsOrAbsoluteQtConf` fails if one comes back. The installer (9.10) must use the same flags.
- **Never ship an absolute-path `qt.conf`.** Nothing generates one today: our Qt is relocatable, so it finds its prefix from the app folder. A `qt.conf` with `Prefix=C:/Qt/...` or any absolute `Plugins=`/`QmlImports=` would make the app load plugins from a folder an attacker may be able to create. If one is ever needed, it uses relative paths only (`Prefix = .`); the deploy test checks it.
- Screenshot or measure the running app with `tools\snap-window.ps1 -Exe <exe> -Out <png>`.

- **Qt must have debug libraries for Debug builds.** MSVC can't mix a debug-CRT app with release-CRT Qt DLLs: STL types change layout across the boundary. (Found in Phase 0: `QString::fromStdWString` silently returned empty strings.) `tools/build-qt.ps1` builds `-debug-and-release`, and `app/CMakeLists.txt` refuses to build the app in Debug without `Qt6Cored.dll`.
- **Log lines below Error are buffered.** A hard kill (`Stop-Process`, a crash) can lose recent Info lines. Close the app gracefully when you need a complete log. Crash handling in Phase 9 adds a flush-on-crash handler.

- `/Zc:preprocessor` is required for `__VA_OPT__` in `YTM_LOG`.
- Includes are written from the repo root (`#include "engine/Public/Core/Logger.h"`); the root is on the include path through `ytm_compile_options`.
- The generated `Version.h` lives in `build/<preset>/generated/`.
