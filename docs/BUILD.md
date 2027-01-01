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
    B --> A["Unrecorded.exe (Qt)"]
```

## Toolchain (Windows)

| Tool | Version | Source | Notes |
|---|---|---|---|
| MSVC | 14.51 (VS Build Tools 2026) | Visual Studio Installer | C++ workload + Windows SDK 10.0.26100 |
| CMake / Ninja | 4.3.1 / 1.13.2 | bundled with VS (or CLion) | `dev-shell.ps1` puts them on PATH |
| vcpkg | commit `2ab92b4e3e752f1f9d4bf4385f840c52d211e1ef`, tool 2026-10-29 | `git clone https://github.com/microsoft/vcpkg C:\dev\vcpkg` | Pinned and audited (`docs/DEPENDENCIES.md`). Verify `vcpkg.exe` with `Get-AuthenticodeSignature`: it must say Valid, Microsoft Corporation |
| Qt | 6.12.1 LTS | `tools/build-qt.ps1` (source build, SHA-256 verified; `tools/qt-source.ps1` does the check, shared with the Android build) | Modules: qtbase, qtshadertools, qtsvg, qtimageformats, qtdeclarative |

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

> **Warning: the build folders reach the runtime through junctions.** Windows PowerShell 5.1's `Remove-Item -Recurse` (and some cleanup scripts) follows a junction and deletes the *target's* files, emptying the one shared copy in `local/webview2-fixed` for every build and worktree. That happened on 2026-11-26. Remove a build folder's `WebView2Runtime` link with `cmd /c rmdir <path>` (removes only the link) before deleting the folder, and if sign-in or the fallback suddenly reports an old runtime, re-run `tools\webview2-fixed.ps1 -Cab <cab>` after deleting the empty runtime folder.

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

### Android compile check (Phase 14.1, no vcpkg)

The engine's POSIX and Android platform files (`engine/PlatformSources.cmake`) and the portable core files above them are compiled with the NDK's clang for `aarch64-linux-android30` (minSdk 30, ADR-0260), `-std=c++23 -fsyntax-only`, the Android warning set and `-Werror`. It needs only the NDK, no vcpkg packages, and runs on the Windows desktop:

```powershell
cmake -P tools/android/check-posix.cmake                      # newest NDK under %LOCALAPPDATA%\Android\Sdk\ndk
cmake -DNDK=C:/path/to/ndk -P tools/android/check-posix.cmake  # or $env:ANDROID_NDK_ROOT
```

Files whose headers need vcpkg packages (OpenSSL, nlohmann-json; `YTM_ENGINE_SEAM_SOURCES_POSIX_DEPS`) are checked only with the Android vcpkg headers: it uses `build/android-debug/vcpkg_installed/arm64-android-ytm/include` when that exists, or `-DDEPS_INCLUDE=<dir>`; otherwise it lists them as skipped.

Run it after touching any file under `engine/Private/Platform/Posix` or `Android`, or a portable file it lists.

### Android engine build and link check (Phase 14.1)

The whole engine library builds for Android with the `android-debug` preset (toolchain in "Android" above), and a link check proves no portable file calls a platform function that has no Android or POSIX implementation:

```powershell
. .\tools\dev-shell-android.ps1
cmake --preset android-debug -DCMAKE_CXX_SCAN_FOR_MODULES=OFF
cmake --build build/android-debug --target ytm_engine
powershell -File tools\android\check-engine-link.ps1   # links libytm_engine.a into a throwaway .so with --no-undefined
```

`check-engine-link.ps1 -BuildDir <dir>` takes a relative or absolute build folder and reads `ANDROID_ABI` from its `CMakeCache.txt`, so it checks an `android-x64-debug` tree (x86_64, `x64-android-ytm`) as well as an arm64 one.

In a worktree, reuse an existing Android vcpkg tree instead of rebuilding OpenSSL and friends: `-DVCPKG_MANIFEST_INSTALL=OFF -DVCPKG_INSTALLED_DIR=<copy of build/android-debug/vcpkg_installed>` on the configure line and `-VcpkgInstalled <same dir>` on the link check. Several POSIX files are still fail-closed stubs (ANDROID_PORTABILITY.md "Port status"), so linking proves completeness, not behaviour. The tree needs `utf8proc` (search folding, 14.1.4) besides the ports above; an older copy gets it with `vcpkg install utf8proc:arm64-android-ytm --classic --x-install-root=<dir> --overlay-triplets=triplets --overlay-ports=ports`.

### POSIX crypto vectors (Phase 14.1.2)

The crypto known-answer suite (`tests/engine/Crypto/CryptoVectors.cpp`) runs against CNG in `ytm_engine_tests`. To run the same vectors against the POSIX backend (`Platform/Posix/Hash.cpp`, `AesGcm.cpp`, `SecureMemory.cpp`) and OpenSSL libcrypto, without a phone:

```powershell
powershell -File tools\android\check-crypto-posix.ps1
```

It takes the OpenSSL 3.5.10 tarball from `$VCPKG_ROOT/downloads` (or GitHub's release) and refuses it unless its SHA-512 is the one `ports/openssl/portfile.cmake` pins. It then builds libcrypto with the Android Configure options (`no-legacy no-engine no-apps no-docs` and the rest) inside the pinned Alpine image from `server/jam/Dockerfile` (`docker run`, repository and tarball mounted read-only), compiles the engine files with `g++ -std=c++23 -Werror`, and runs the vectors and 200 random HKDF cross-checks against OpenSSL's own `EVP_KDF`. It needs Docker Desktop running; nothing is installed on the host. It is x86_64 Linux, not arm64 Android: the device run is 14.1.9.

### Where the builds are

There is one build of each kind, always in the same place at the project root. Nothing else in the repo is a build to run.

| What | Where | Run |
|---|---|---|
| **The current dev build** (Debug) | `build/win-debug/` | `build\win-debug\app\Unrecorded.exe`, `build\win-debug\cli\ytm-cli.exe` |
| Release build (what packaging uses) | `build/win-release/` | `build\win-release\app\Unrecorded.exe` |
| Installer, portable zip, symbols | `out/` (`tools\package.ps1`) | `out\Unrecorded-<version>-setup.exe` |
| Local CI's own checkout and build | `local/ci/work/` (`tools\ci\run-ci.ps1`) | not for running; results in `local/ci/latest.json` |

Subagents build inside their git worktree under `.claude/worktrees/`. Each worktree is a full copy with its own 4 to 8 GB build. A worktree is removed as soon as its branch is merged; the branch stays. Unlink the `WebView2Runtime` junctions first (warning above), then run `git worktree remove --force <path>`. `git worktree list` should show only the main checkout and `local/ci/work`.

## Packaging and release

```mermaid
flowchart LR
    V["project(VERSION)<br/>CMakeLists.txt"] --> B["win-release<br/>YTM_RELEASE_BUILD=ON"]
    B --> S["out/dist/Unrecorded<br/>exe + jsbox + vcpkg DLLs + MSVC CRT"]
    S --> W["windeployqt + qmlimportscanner<br/>M6 allowlist"]
    W --> C{"checks: no PDB, imageformats<br/>qjpeg/qwebp/qsvg, no qmltooling,<br/>no debug Qt, no absolute qt.conf"}
    C --> Z["portable.zip"]
    C --> I["Inno Setup 7.1.1<br/>setup.exe (per user)"]
    B --> P["symbols.zip (PDBs)"]
    Z & I & P --> H["SHA256SUMS"]
```

```powershell
powershell -ExecutionPolicy Bypass -File tools\package.ps1            # build + package everything
powershell -ExecutionPolicy Bypass -File tools\package.ps1 -SkipBuild # repackage an existing build
#   -NoInstaller                portable zip + symbols only (no Inno Setup needed)
#   -WebView2RuntimeDir <dir>   bundle a Microsoft-signed Fixed Version WebView2 runtime (~200 MB, ADR-0080)
#   -Sign / -SignMode <mode>    Authenticode-sign dist, the uninstaller and setup.exe ("Signing" below; off by default)
#   -SignDryRun                 list what would be signed or kept, then stop
#   -SkipCveCheck               skip the known-vulnerability gate (offline packaging only)
```

- **CVE gate first.** Before building, `package.ps1` runs `tools\cve-check.ps1`. It checks every pin (vcpkg ports at the baseline, Qt, Node, Caddy, the images, Inno Setup, DXC, the Jam server's npm packages) against OSV.dev and runs `npm audit --omit=dev`. Packaging stops if an advisory matches a pinned version and isn't reviewed in `docs/cve-allowlist.json`, or if the check couldn't run (offline, or a pin no longer matches `docs/dependencies.lock.json`). Run it on its own with `powershell -ExecutionPolicy Bypass -File tools\cve-check.ps1`; details and exit codes are in `docs/DEPENDENCIES.md` "Automated CVE check". The local CI runs it as its `cve` step.

- Output in `out/`: `Unrecorded-<v>-setup.exe` (about 26 MB), `Unrecorded-<v>-portable.zip`, `Unrecorded-<v>-symbols.zip` (PDBs, never in the dist folder) and `SHA256SUMS`, which lists every release file in `out/`: each run first deletes the release files and `SHA256SUMS` an earlier run left there (an older version, or a `setup.exe` from before a `-NoInstaller` run). The staged folder is `out/dist/Unrecorded/` (about 110 MB unpacked).
- It reconfigures `build/win-release` with `YTM_RELEASE_BUILD=ON` and `YTM_BUILD_TESTS=OFF`; run `cmake --preset win-release -DYTM_RELEASE_BUILD=OFF -DYTM_BUILD_TESTS=ON` to go back to a dev release build.
- The installer script is `tools/installer/Unrecorded.iss` (per user, see `docs/PLATFORM_WINDOWS.md`). Inno Setup 7.1.1 is installed per user under `%LOCALAPPDATA%\Programs\Inno Setup 7` (gate in `docs/DEPENDENCIES.md`); `package.ps1` checks ISCC's Authenticode signer (Pyrsys B.V.) before running it.
- The release is **unsigned by default** (no certificate yet). Optional Authenticode signing is built in; see "Signing" below.
- Brand assets come from `python -I tools/brand/make_brand.py` (standard library only); re-run it after changing the mark and commit the output.

### Signing (M9-47, ADR-0144)

```mermaid
flowchart LR
    CFG["-Sign / -SignMode<br/>UNRECORDED_SIGN_*"] --> ST["signtool.exe<br/>newest SDK, Microsoft-signed?"]
    D["out/dist/Unrecorded<br/>(checked)"] --> PL{"each PE file"}
    PL -->|"NotSigned<br/>(ours, Qt, vcpkg)"| SG["signtool sign /fd SHA256<br/>/tr url /td SHA256"]
    PL -->|"Valid (Microsoft CRT,<br/>WebView2 loader)"| KEEP["kept as is"]
    PL -->|"broken signature"| FAIL["build fails"]
    SG --> VF{"every PE Valid,<br/>ours timestamped, one subject,<br/>signtool verify /pa /all"}
    KEEP --> VF
    VF -->|ok| ZIP["portable.zip"]
    VF -->|ok| ISCC["ISCC /DSign=1<br/>SignTool = sign-file.ps1"]
    ISCC --> UN["uninstaller signed + checked"] --> SETUP["setup.exe signed + checked"]
    ZIP & SETUP --> SUMS["SHA256SUMS"]
```

Off by default: without `-Sign`, `-SignMode` or `UNRECORDED_SIGN_MODE` the package is built exactly as before. Turned on, every unsigned PE in the dist folder is signed, files that already carry a valid signature (Microsoft's VC runtime, the WebView2 loader, a bundled Fixed Version runtime) are never re-signed, a file whose signature doesn't verify fails the build, and then **every** PE must be validly signed or the build fails. ISCC signs the uninstaller while compiling and then `setup.exe` (`SignTool=` and `SignedUninstaller=yes` in `Unrecorded.iss`, only with `/DSign=1`), each checked by `tools/sign-file.ps1`; `package.ps1` checks `setup.exe` again. All signatures are SHA-256 with an RFC 3161 SHA-256 timestamp, so they stay valid after the certificate expires. `signtool.exe` is the newest Windows SDK copy and must be Microsoft-signed (like the vcpkg and ISCC checks).

```powershell
# A certificate in Cert:\CurrentUser\My (a hardware token or an HSM-backed certificate shows up there):
$env:UNRECORDED_SIGN_CERT_THUMBPRINT = '<40 hex digits>'
powershell -ExecutionPolicy Bypass -File tools\package.ps1 -SignMode store
# Azure Artifact Signing (formerly Trusted Signing); sign in first (az login) so the dlib finds a credential:
$env:UNRECORDED_SIGN_DLIB = 'C:\...\bin\x64\Azure.CodeSigning.Dlib.dll'   # Microsoft.ArtifactSigning.Client
$env:UNRECORDED_SIGN_METADATA = 'C:\...\metadata.json'                     # Endpoint, CodeSigningAccountName, CertificateProfileName
powershell -ExecutionPolicy Bypass -File tools\package.ps1 -SignMode trusted-signing
# What would be signed and kept, without signing:
powershell -ExecutionPolicy Bypass -File tools\package.ps1 -SkipBuild -SignMode store -SignDryRun
# Test the pipeline (throwaway self-signed certificate, temp folder, needs the network for the timestamp):
powershell -ExecutionPolicy Bypass -File tools\signing-selftest.ps1
```

| Variable | Meaning |
|---|---|
| `UNRECORDED_SIGN_MODE` | `none` (default), `store`, `pfx`, `trusted-signing` (`-SignMode` overrides) |
| `UNRECORDED_SIGN_CERT_THUMBPRINT` | `store`: SHA-1 thumbprint in `Cert:\CurrentUser\My` (`-SignThumbprint`) |
| `UNRECORDED_SIGN_PFX`, `UNRECORDED_SIGN_PFX_PASSWORD` | `pfx`: tests and legacy keys only (public CAs can't issue exportable code-signing keys since 2023-06-01). The password is never printed, but signtool gets it on its command line while it runs |
| `UNRECORDED_SIGN_DLIB`, `UNRECORDED_SIGN_METADATA` | `trusted-signing`: the dlib must be Microsoft-signed; the endpoint must be `https://<region>.codesigning.azure.net` |
| `UNRECORDED_SIGN_TIMESTAMP_URL` | RFC 3161 server; default `http://timestamp.digicert.com`, or `http://timestamp.acs.microsoft.com` for trusted-signing (`-SignTimestampUrl`) |
| `UNRECORDED_SIGNTOOL` | an explicit signtool.exe (still must be Microsoft-signed) |

- **Third-party DLLs.** Qt (built from source) and the vcpkg DLLs ship unsigned, so they get our signature: it says "this is the file Unrecorded shipped", which is what Smart App Control, WDAC/AppLocker publisher rules and EDR tools look at. It doesn't claim authorship. Files signed by their publisher keep that signature.
- **The self-test** (`tools/signing-selftest.ps1`) checks config errors, the dry run, failure on unsigned and on tampered files, real signing with a throwaway self-signed certificate (created in `Cert:\CurrentUser\My`, exported to a temp PFX, removed from the store at once, never trusted), SHA-256 digest and timestamp, that the Microsoft-signed file is untouched, `sign-file.ps1`, and `Unrecorded.iss` with SignTool on and off. Only the self-test may accept the untrusted throwaway root; `package.ps1` refuses to run while `UNRECORDED_SIGN_SELFTEST` is set.
- **Getting a certificate** (options and costs): `docs/PLATFORM_WINDOWS.md` "Code signing".

**Version (ADR-0083).** The one source is `project(ytm_desktop VERSION x.y.z)`. It flows into `Version.h`, the exe's VERSIONINFO, About, the update check, the installer and the release tag check. Dev builds show `x.y.z-dev+<short sha>` (the SHA is refreshed at build time by `cmake/GitRevision.cmake`); `YTM_RELEASE_BUILD=ON` shows `x.y.z`.

**Releasing.** Bump `project(VERSION)`, update `docs/ROADMAP.md`, commit, then push a tag `v<x.y.z>`. Release tags are always plain `v<x.y.z>`: `project(VERSION)` can't carry a pre-release suffix and the update check never offers pre-releases, so the workflow refuses a tag like `v1.2.0-rc.1`. `.github/workflows/release.yml` checks that the tag matches, runs the engine tests, builds (Qt 6.12.1 from the verified source build, cached between runs), packages, attests build provenance for all four published files (installer, portable zip, symbols, `SHA256SUMS`) and creates a **draft** release. Test the installer on a clean VM, then publish the draft by hand. The first run may spend hours building Qt; if it hits the runner limit, run `tools\package.ps1` locally and upload the four files to the draft with `gh release upload v<x.y.z> out\...`.

## Adding a dependency

1. Go through the **security gate** first ([`CONTRIBUTING.md`](../CONTRIBUTING.md) rule 2): check CVEs and provenance, and record the result in `docs/DEPENDENCIES.md`.
2. Add it to `vcpkg.json` (versions come from `builtin-baseline`; use `overrides` only to pin past the baseline).
3. Use `find_package(... CONFIG REQUIRED)` in the relevant `CMakeLists.txt`. Link PRIVATE unless it appears in a public header.
4. Never vendor code without recording the exact commit and hash in `DEPENDENCIES.md`.
5. Add it to `docs/dependencies.lock.json`: version, upstream tag and the tag's commit (`git ls-remote <repo> refs/tags/<tag>^{}`), or its OSV ecosystem and name. `tools\cve-check.ps1` fails while a vcpkg dependency has no entry, or when an entry no longer matches the pin.

## Android (Phase 14 toolchain, ADR-0248, ADR-0249)

```mermaid
flowchart LR
    SRC[("C:\dev\qt-src\6.12.1<br/>tarballs checked against<br/>tools/qt-6.12.1.sha256")] --> HQ["tools/build-qt.ps1<br/>msvc2022_64 (host Qt)"]
    SRC --> AQ["tools/build-qt-android.ps1<br/>android_arm64_v8a (phones)<br/>android_x86_64 (emulator)"]
    HQ -->|"QT_HOST_PATH<br/>moc, rcc, qmlcachegen, qsb,<br/>androiddeployqt"| AQ
    GR[("C:\dev\gradle<br/>GRADLE_USER_HOME")] -->|"Qt's Java parts"| AQ
    DS["tools/dev-shell-android.ps1<br/>SDK, NDK r30, JDK 21,<br/>CMake/Ninja, no MSVC"] --> P["cmake --preset android-debug<br/>or android-x64-debug"]
    VC[("vcpkg + arm64-android-ytm<br/>or x64-android-ytm,<br/>chained with the NDK toolchain")] --> P
    AQ -->|"QT_ROOT_ANDROID<br/>QT_ROOT_ANDROID_X86_64"| P
    P --> H["app-android-hello_make_apk<br/>androiddeployqt + Gradle 9.9.4"]
    H --> APK["debug-signed APK<br/>apksigner verify"]
    P --> T["native test binaries<br/>(ytm-android-smoke)"]
    EM["tools/android/emulator.ps1<br/>ytm-api30 / ytm-api37<br/>headless x86_64"] --> RUN
    T -->|"ctest: CMAKE_CROSSCOMPILING_EMULATOR"| RUN["tools/android/adb-run.ps1<br/>adb -s emulator-NNNN"]
    APK --> RA["tools/android/run-apk.ps1<br/>install, start, logcat, screenshot"]
    EM --> RA
```

### Toolchain (Android)

| Tool | Version | Source | Notes |
|---|---|---|---|
| Android NDK | **r30, 30.0.16248370** | `sdkmanager "ndk;30.0.16248370"` | The NDK Qt 6.12 is built and tested with (Qt "Supported Configurations"). Clang 21 |
| SDK platform | **android-37.0** (r02) | `sdkmanager "platforms;android-37.0"` | compileSdk; Qt 6.12's default for its Java code |
| SDK build-tools | **37.0.0** | `sdkmanager "build-tools;37.0.0"` | `apksigner`, `zipalign`, `aapt2` |
| SDK cmdline-tools, platform-tools | 24.0, 37.0.3 | Android Studio SDK Manager | `sdkmanager`, `avdmanager`; `adb` only through `tools/android/*.ps1` |
| Emulator | **37.3.10** (stable channel) | `sdkmanager --channel=0 emulator` | Uses WHPX (Windows Hypervisor Platform); `emulator.ps1 check` says whether it's usable. Signed by Google LLC |
| System images | **`system-images;android-30;google_apis;x86_64` r16**, **`system-images;android-37.0;google_apis;x86_64` r8** | `sdkmanager --channel=0 "<package>"` | Google APIs (userdebug), not Play Store. The oldest and newest API levels the app supports |
| JDK | **Temurin 21.0.13.1+2** | adoptium.net | `%LOCALAPPDATA%\Programs\Temurin\jdk-21.0.13.1+2`, Authenticode: Eclipse Foundation |
| Gradle | 9.5.1 (Qt's own Java build), **9.9.4 (APKs)** | services.gradle.org, SHA-256 pinned in each `gradle-wrapper.properties` | APKs override Qt's template pin (ADR-0248) |
| Android Gradle Plugin | 9.2.1 | Google Maven | Pinned by Qt 6.12.1's templates |
| Qt for Android | 6.12.1: `C:\dev\Qt\6.12.1\android_arm64_v8a` (phones), `C:\dev\Qt\6.12.1\android_x86_64` (emulator) | `tools/build-qt-android.ps1 [-Abi x86_64]` | Same modules and the same verified sources as the desktop; release-only |
| API levels | minSdk **30** (Android 11), targetSdk and compileSdk **37** | user decision (ADR-0260); Qt 6.12 supports API 28 to 37 | `ANDROID_PLATFORM=android-30` and `ANDROID_MIN_SDK_VERSION=30` in the presets, `VCPKG_CMAKE_SYSTEM_VERSION 30` in both Android triplets. Qt itself is built for its own minimum, `android-28`, which runs on 30 and up |

All pins, CVE checks and provenance are in `docs/DEPENDENCIES.md`: "Audit 2026-12-29: Android toolchain" and "Audit 2026-12-30: Android emulator, x86_64 Qt and vcpkg". `dev-shell-android.ps1` warns when an installed SDK package isn't the pinned revision.

### First-time setup (Android)

```powershell
# 1. SDK packages (Android Studio's SDK Manager or the cmdline-tools' sdkmanager), stable channel:
sdkmanager --channel=0 "ndk;30.0.16248370" "platforms;android-37.0" "build-tools;37.0.0" "platform-tools" "emulator" `
    "system-images;android-30;google_apis;x86_64" "system-images;android-37.0;google_apis;x86_64"
# 2. The desktop Qt first (it's the host Qt), then Qt for Android, once per ABI. Each takes 45 to 65
#    minutes and about 10 GB of scratch space. Run it in its own console, or detached with file redirection (below).
powershell -ExecutionPolicy Bypass -File tools\build-qt-android.ps1               # arm64-v8a, phones
powershell -ExecutionPolicy Bypass -File tools\build-qt-android.ps1 -Abi x86_64   # x86_64, emulator
python -I tools\verify-gradle-cache.py --gradle-home C:\dev\gradle   # every Maven artifact vs. its repository's .sha1
# 3. The emulator: check the hypervisor, then create the two AVDs (ytm-api30, ytm-api37; pixel_6, 3 GB RAM, 4 GB data).
.\tools\android\emulator.ps1 check
.\tools\android\emulator.ps1 create
```

`build-qt-android.ps1` resolves Qt's Gradle dependencies as its own step (Qt 6.12 refuses to download during the build). Then it configures qtbase with `-qt-host-path`, `-android-sdk`, `-android-ndk`, `-android-ndk-platform android-28` and `-android-abis <abi>`, and the other modules with `qt-configure-module`. Qt's configure turns on `-fstack-protector-strong`, libc++ hardening, `-z relro -z now` and `-ftrivial-auto-var-init=pattern` for this toolchain (see `config.summary` in the qtbase build folder).

**Running the Qt build unattended.** Don't wrap it in `*>&1 | Tee-Object`: Windows PowerShell 5.1 turns Gradle's stderr lines into error records, and the script's `$ErrorActionPreference = 'Stop'` ends the build on the first one. Redirect at the process level instead. If the build must outlive the shell that started it (an agent session, for example), start it through WMI, so it isn't in that shell's job object:

```powershell
$log = 'C:\dev\qt-build\6.12.1-android_x86_64.log'
Invoke-CimMethod Win32_Process Create -Arguments @{ CurrentDirectory = 'C:\dev\qt-build'; CommandLine =
  "cmd.exe /c powershell.exe -NoProfile -ExecutionPolicy Bypass -File $PWD\tools\build-qt-android.ps1 -Abi x86_64 > `"$log`" 2> `"$log.err`"" }
```

### Everyday (Android)

```powershell
. .\tools\dev-shell-android.ps1             # sets ANDROID_SDK_ROOT/NDK_ROOT/NDK_HOME, JAVA_HOME, GRADLE_USER_HOME, VCPKG_ROOT,
                                            # QT_HOST_PATH, QT_ROOT_ANDROID, QT_ROOT_ANDROID_X86_64; CMake/Ninja on PATH
# Phone ABI (arm64-v8a):
cmake --preset android-debug                # or android-release (RelWithDebInfo)
cmake --build --preset android-debug --target app-android-hello_make_apk
apksigner verify --verbose --print-certs build\android-debug\tools\android-hello\android-build\build\outputs\apk\debug\android-build-debug.apk

# Emulator ABI (x86_64): build, boot an emulator, run the native tests and the APK on it.
cmake --preset android-x64-debug
cmake --build --preset android-x64-debug               # engine, test suites, ytm-cli, the hello APK, ytm-android-smoke
.\tools\android\emulator.ps1 start -Api 30            # headless; prints emulator-5570 (API 37: emulator-5572)
$env:YTM_ANDROID_SERIAL = 'emulator-5570'
ctest --preset android-x64-debug -LE "live|jam" -j 3   # each test runs on the emulator through adb-run.ps1 (TESTING.md)
.\tools\android\jam-conformance.ps1 -BuildDir build\android-x64-debug   # JamTransportConformance against node on this PC
.\tools\android\run-apk.ps1 -Apk build\android-x64-debug\tools\android-hello\android-build\build\outputs\apk\debug\android-build-debug.apk
.\tools\android\emulator.ps1 stop -Api 30
```

- **Never a phone from these scripts.** A phone may be plugged in over USB. Every adb call in `tools/android/` is `adb -s emulator-NNNN …` through `AndroidEmulatorCommon.ps1`, which accepts a serial only if it looks like `emulator-NNNN`, a local qemu process listens on that console port, and the device reports `ro.boot.qemu=1` (or `ro.kernel.qemu=1`). Running emulators are found from their listening ports, not from `adb devices`. Don't run bare `adb` commands either: always pass `-s emulator-NNNN`.
- **`emulator.ps1`** commands: `check` (hypervisor), `create [-Api 30|37]`, `start -Api 30|37`, `stop [-Api …|-Serial …]`, `list`. `start` runs `-no-window -no-audio -no-boot-anim -no-snapshot -gpu swiftshader_indirect` on a fixed console port (API 30: 5570, API 37: 5572; Android Studio's own start at 5554). It waits for `sys.boot_completed` and the package manager, wakes and unlocks the screen, turns animations off, and sets `hide_error_dialogs` so ANR and crash dialogs never cover a screenshot (crashes still show in logcat, which `run-apk.ps1` checks). `-Snapshot` uses quick boot, and `-Window` shows the window. The emulator's own log goes to `out\android\emulator-<port>.log`. A cold boot took 72 s to 5.5 min here, depending on how loaded the PC was. On API 37, System UI and GMS often report an ANR in the first minutes under software rendering: without `hide_error_dialogs`, the "System UI isn't responding" dialog covered the hello app in the screenshot while the app itself ran normally.
- **`adb-run.ps1 [-Serial s] [-Lib dir|.so]… [-File path]… [-Keep] <binary> [args…]`** reads the binary's `DT_NEEDED` entries (NDK `llvm-readelf`, recursively). It pushes the libraries it finds next to the binary, in `-Lib` folders, or in the NDK (`libc++_shared.so`), skipping the platform's own libraries. Then it runs the binary in a fresh `/data/local/tmp/ytm-run/<name>-<id>` with `LD_LIBRARY_PATH`, `TMPDIR` and `YTM_TEST_HOME_ROOT` pointing inside that folder, streams stdout and stderr, deletes the folder, and exits with the binary's exit code (125 if it failed before running it). Options go before the binary; everything after it is the binary's. That is `CMAKE_CROSSCOMPILING_EMULATOR`'s convention, which the `android-x64-debug` preset sets. The gtest executables use `gtest_discover_tests(... DISCOVERY_MODE PRE_TEST)`, so discovery runs on the emulator when ctest starts; adb-run pulls the `--gtest_output=json:` file CMake's discovery asks for back to the host path. Since 14.1.9 it also: keeps a cache folder per host binary (`/data/local/tmp/ytm-run/cache/<name>-<hash>`) and pushes the binary, libraries and `-File` data again only when their stamp changes (`-Fresh` forces a fresh folder); sets device environment from `-Env NAME=VALUE` and the host variable `YTM_ANDROID_ENV` (`NAME=VALUE;…`), with `@HOME@` and `@TMP@` replaced by the run's scratch folders; pushes extra data from the host variable `YTM_ANDROID_PUSH` (`path;path`); and retries a failed `adb push` up to three times with `--sync` (the adb server drops transfers while it reconnects to another device). Targets add their own data with the target property `CROSSCOMPILING_EMULATOR` (`tests/CMakeLists.txt`, `cli/CMakeLists.txt`).
- **`jam-conformance.ps1 -BuildDir <dir> [-Serial s] [-CtestArgs …]`** starts `tests/engine/Jam/ws-conformance-server.mjs` with node on this PC, `adb reverse`s its plain and TLS ports (127.0.0.1 on both ends), hands its first line to the test through `YTM_ANDROID_PUSH`/`YTM_ANDROID_ENV` (`YTM_JAM_CONFORMANCE_SERVER`), runs `ctest -R JamTransportConformance -LE "live|jam"`, and removes the forwards and stops node afterwards.
- **AMediaCodec in a native executable** needs a binder thread pool from API 37 on, or the Codec2 HAL stops after a few buffers. The NDK ships no header for `ABinderProcess_startThreadPool`, so `tests/common/AndroidBinderThreadPool.cpp` looks it up in `libbinder_ndk.so` when the executable loads; every Android test executable and `ytm-cli` link it. The app process has a thread pool already.
- **`ytm-android-smoke`** (`tools/android/smoke`, Android builds only) is the test of the test runner. It links a shared library of ours plus `libc++_shared.so`, prints its ABI and arguments, and exits with `--exit N`. `ctest` runs it twice: `android_smoke_runs` checks the output, and `android_smoke_exit_code` passes only if exit code 3 reaches ctest.
- **`run-apk.ps1 -Apk <apk> [-Serial s] [-Name n] [-SettleSec 15]`** installs the APK (`install -r -t`), clears logcat, starts `QtActivity` with `am start -W`, waits, and checks the process is still alive with no fatal log line from it. It saves `out\android\<name>.logcat.txt` and `out\android\<name>.png` (`adb exec-out screencap -p`). `out\` isn't committed.
- **Use a fresh PowerShell** for `dev-shell-android.ps1`: it does not load MSVC, removes any MinGW directory from `PATH`, and points `VCPKG_ROOT` at the pinned clone. The vcpkg clone is shared by every worktree: a configure may print "waiting to take filesystem lock" while another one installs.
- **What the presets build:** `android-debug` and `android-release` build the engine libraries (`YTM_BUILD_TESTS`, `YTM_BUILD_CLI` and `YTM_BUILD_APP` are OFF), `ytm-jsbox`, `ytm_drift_analysis`, `ytm-android-smoke` and the `app-android-hello` smoke test; vcpkg installs the manifest without the `tests` feature (`VCPKG_MANIFEST_NO_DEFAULT_FEATURES`). `android-x64-debug` is `android-debug` with the `x64-android-ytm` triplet, `ANDROID_ABI=x86_64`, Qt from `QT_ROOT_ANDROID_X86_64`, and `adb-run.ps1` as the crosscompiling emulator; since 14.1.9 it also turns on the `tests` feature, `YTM_BUILD_TESTS` and `YTM_BUILD_CLI` (the engine test suites, `ytm_search_bench_tests`, `ytm_aac_decoder_check` and `ytm-cli` run on the emulator). Its test preset runs one test at a time and excludes `live` and `jam`.
- **Clang finds what MSVC doesn't:** the Android build shows warnings MSVC's /W4 never raises (`-Wmissing-designated-field-initializers`, `-Wcomment`, a few unused variables). They are not errors; fix them when touching those files. `-DCMAKE_CXX_SCAN_FOR_MODULES=OFF` on the configure line keeps one failing dependency scan from hiding every other error.
- **Windows-only pieces are gated, not deleted:** `webview2` (and its `wil`) is `"platform": "windows"` in `vcpkg.json`; `engine/Private/Platform/Win/*`, the Media Foundation and WinHTTP links, the delay-load list, `mcp-shim` and the `drift-meter` capture exe are inside `if (WIN32)`.
- **Compile SDK is pinned** to `android-37.0` with the target property `QT_ANDROID_COMPILE_SDK_VERSION`; unset, Qt picks the newest platform installed. Qt's default manifest also asks for `READ/WRITE_EXTERNAL_STORAGE`, and androiddeployqt deploys every image-format and `qmltooling` plugin: trim both for the real app, as the desktop does (`YTM_DEPLOY_EXCLUDES`).
- **The APK is signed with the Android debug key** (`%USERPROFILE%\.android\debug.keystore`, created by the Android Gradle Plugin on first use). It is for development only, never for release.
- **`app-android-hello`** (`tools/android-hello`) is a minimal Qt Quick app, `qt_add_executable` + `qt_add_qml_module`, package `com.unsignedhub.unrecorded` (the app's ID), minSdk 30, targetSdk 37. It links no engine code. Its `android/` folder is its `QT_ANDROID_PACKAGE_SOURCE_DIR`; today it holds only the Gradle 9.9.4 wrapper pin. The x86_64 build starts and renders on both emulators.
- **Gradle home:** `C:\dev\gradle` holds the Gradle distributions and every Maven artifact the Android builds resolve, apart from any other Android project on the machine. Re-run `tools\verify-gradle-cache.py` after anything new is resolved.

### The app APK and the lifetime spike (Phase 14.2)

`app/android/` is the real app: `libytm_engine.so` (the engine plus `EngineHost`, ADR-0286), the Qt executable `Unrecorded` (the phone UI: `ytm_ui` from `app/`, ADR-0326), and the Kotlin glue and manifest in `app/android/package/` (its `QT_ANDROID_PACKAGE_SOURCE_DIR`). It builds with any Android preset (`YTM_BUILD_ANDROID_APP`, ON by default):

```powershell
. .\tools\dev-shell-android.ps1
cmake --preset android-x64-debug -DCMAKE_CXX_SCAN_FOR_MODULES=OFF -DVCPKG_MANIFEST_INSTALL=OFF   # emulator; android-debug for arm64
cmake --build build\android-x64-debug --target Unrecorded_make_apk
# -> build\android-x64-debug\app\android\android-build\build\outputs\apk\debug\android-build-debug.apk

# The 14.2.0 lifetime spike (ADR-0292) on an emulator; never on a phone (the script refuses non-emulator serials):
.\tools\android\emulator.ps1 start -Api 30
.\tools\android\spike-lifetime.ps1 -Serial emulator-5570 -Apk <apk>                 # stock Qt behaviour
.\tools\android\spike-lifetime.ps1 -Serial emulator-5570 -Apk <apk> -KeepProcess    # the detach + restart design
# -> build\spike\spike-<mode>.txt, logcat-<mode>.txt and screenshots

# The AndroidHost self-test (14.2.2, ADR-0293): every IAndroidHost method on the emulator, including the
# 14.1.3 user-CA test. Needs adb root (a Google APIs image, not Play), Git's openssl and Python. It installs
# a throwaway test CA as a user CA, sets a global proxy, serves https on the host's port 8443 for
# 10.0.2.2, and undoes all three afterwards.
.\tools\android\host-selftest.ps1 -Serial emulator-5570 -Apk <apk>
# -> build\selftest\selftest-report.txt (PASS/FAIL lines, RESULT ok) and selftest-logcat.txt

# The backup check (14.2.3): marker files in every app dir, a control backup, then `bmgr backupnow` for
# the app through the local transport; the store must hold nothing of the app.
.\tools\android\backup-check.ps1 -Serial emulator-5570 [-Apk <apk>]
# -> build\backup-check\backup-check.txt

# The phone UI check (14.2.6, 14.5.7; TESTING.md "Phone UI on the emulator"): splash, first run, font and
# animator scale, dark mode, cutout, palette, haptics, share, picker, keep-screen-on, predictive back.
# Airplane mode during the run; every setting it changes is put back.
.\tools\android\ui-check.ps1 -Serial emulator-5570 [-Apk <apk>]
# -> build\ui-check\emulator-5570\ui-check.txt, logcat.txt and screenshots
```

- **Gradle dependency verification (ADR-0289):** `app/android/package/gradle/verification-metadata.xml` is copied into the build by androiddeployqt, and Gradle then rejects any artifact whose SHA-256 isn't listed. After changing a dependency in `build.gradle`, delete the copy in `android-build/gradle/`, build once (online), then regenerate and copy it back:
  ```powershell
  cd build\android-x64-debug\app\android\android-build
  .\gradlew.bat --offline --write-verification-metadata sha256 assembleDebug
  copy gradle\verification-metadata.xml ..\..\..\..\..\app\android\package\gradle\
  python ..\..\..\..\..\tools\verify-gradle-cache.py      # every cached file against its repository's .sha1
  ```
  Then run the CVE and provenance checks in DEPENDENCIES.md ("Android app Gradle dependencies").
- **Symbols for Android crashes (14.2.5, ADR-0324):** the APK's `.so` files are stripped; every build copies the unstripped `libytm_engine.so` and `libUnrecorded_<abi>.so` to `<build>\symbols\<abi>\`. Archive that folder with every APK you hand out. To resolve a crash report (`crash-…-exit-native.txt`, frames with `pc` offsets and `BuildId`):
  ```powershell
  $ndk = "$env:ANDROID_NDK_ROOT\toolchains\llvm\prebuilt\windows-x86_64\bin"
  & $ndk\llvm-readelf.exe -n build\android-x64-debug\symbols\x86_64\libytm_engine.so   # Build ID must match the report's
  & $ndk\llvm-symbolizer.exe --obj=build\android-x64-debug\symbols\x86_64\libytm_engine.so 0x<pc> 0x<pc> ...
  # or a raw logcat tombstone: adb logcat -d | & "$env:ANDROID_NDK_ROOT\ndk-stack.cmd" -sym build\android-x64-debug\symbols\x86_64
  ```
- **Without `-DVCPKG_MANIFEST_INSTALL=OFF`** a worktree's configure waits on the vcpkg lock that other worktrees hold; with it, the configure reuses the installed tree.

## Gotchas

- **No UTF-8 BOMs** (`.editorconfig`). A BOM at the start of a `.qml` file silently breaks its first `import`: qmlcachegen then can't resolve QtQml types, and loading fails with the misleading "Component is not a type". Windows PowerShell 5's `Set-Content -Encoding utf8` writes a BOM; use `[IO.File]::WriteAllText(path, text, (New-Object Text.UTF8Encoding $false))`.
- **Run `cmake --build --preset win-debug --target ytm_ui_qmllint`** after QML changes: it catches id/property shadowing (`router: router` binds a property to itself) before runtime.
- **Stale QML build output shadows the module.** The app folder is on the QML import path, so a leftover `qmldir`/`qml/*.qml` there (from an older module layout) overrides the compiled module and fails with odd errors ("Component is not a type", "Qt was a singleton at compile time"). The module now builds into `app/YtmDesktop/`; after layout changes, delete stale `qmldir`/`*.qmltypes`/`qml/*.qml` next to the exe (windeployqt's `qml/QtQml`, `qml/QtQuick` stay).
- **Win32 macros** (`IsMaximized`, `CreateWindow`, `GetObject`, ...) rename methods with the same name once `windows.h` is included. Pick names that don't collide.

- **The app runs self-contained, never from PATH.** A post-build `windeployqt` step copies the needed Qt DLLs, plugins and QML modules next to `Unrecorded.exe`, exactly like the installer will. `HardenProcess()` removes PATH and the CWD from DLL search, so a dev run that relied on Qt's `bin` being on PATH fails with "Cannot load library …qtquick2plugind.dll". That's the hardening working as intended.
- **Deployed Qt plugins are an allowlist (M6).** windeployqt runs with `--exclude-plugins qgif,qico,qtga,qtiff,qwbmp,qicns,qpdf --skip-plugin-types qmltooling` (`YTM_DEPLOY_EXCLUDES` in `app/CMakeLists.txt`): image decoders ship only as `qjpeg`, `qwebp` and `qsvg` (our icons), png is built into QtGui, and no QML debugger/profiler plugins. windeployqt never deletes, so a post-build step removes those files if an older build left them. `DeployedRuntimeHasNoRiskyPluginsOrAbsoluteQtConf` fails if one comes back. `tools/package.ps1` uses the same flags and checks the staged release folder the same way.
- **Never ship an absolute-path `qt.conf`.** Nothing generates one today: our Qt is relocatable, so it finds its prefix from the app folder. A `qt.conf` with `Prefix=C:/Qt/...` or any absolute `Plugins=`/`QmlImports=` would make the app load plugins from a folder an attacker may be able to create. If one is ever needed, it uses relative paths only (`Prefix = .`); the deploy test checks it.
- Screenshot or measure the running app with `tools\snap-window.ps1 -Exe <exe> -Out <png>`.

- **Qt must have debug libraries for Debug builds.** MSVC can't mix a debug-CRT app with release-CRT Qt DLLs: STL types change layout across the boundary. (Found in Phase 0: `QString::fromStdWString` silently returned empty strings.) `tools/build-qt.ps1` builds `-debug-and-release`, and `app/CMakeLists.txt` refuses to build the app in Debug without `Qt6Cored.dll`.
- **Log lines below Error are buffered.** A hard kill (`Stop-Process`, a crash) can lose recent Info lines. Close the app gracefully when you need a complete log. Crash handling in Phase 9 adds a flush-on-crash handler.

- `/Zc:preprocessor` is required for `__VA_OPT__` in `YTM_LOG`.
- Includes are written from the repo root (`#include "engine/Public/Core/Logger.h"`); the root is on the include path through `ytm_compile_options`.
- The generated `Version.h` and `GitRevision.h` live in `build/<preset>/generated/`.
