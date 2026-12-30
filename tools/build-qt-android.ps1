# Cross-builds Qt for Android (arm64-v8a, or x86_64 for the emulator) from the SAME verified source tarballs as the desktop
# build (tools/qt-<version>.sha256, checked by tools/qt-source.ps1), with the same module list.
# The desktop Qt (tools/build-qt.ps1) is the host Qt: it supplies moc, rcc, qmlcachegen, qsb
# and androiddeployqt, so it must be built first. ROADMAP 14.0, ADR-0248.
#
# Usage (from a normal PowerShell; the script loads the Android env itself):
#   powershell -ExecutionPolicy Bypass -File tools\build-qt-android.ps1 [-Abi arm64-v8a|x86_64] [-Version 6.12.1] [-Root C:\dev]
# Output: <Root>\Qt\<Version>\android_<abi> (QT_ROOT_ANDROID in tools/dev-shell-android.ps1).

param(
    [string]$Version = '6.12.1',
    [string]$Root = 'C:\dev',
    # Same modules as the desktop build: the app uses Quick, Network and ShaderTools (app/CMakeLists.txt),
    # plus the qsvg and qjpeg/qwebp image plugins.
    [string[]]$Modules = @('qtbase', 'qtshadertools', 'qtsvg', 'qtimageformats', 'qtdeclarative'),
    # arm64-v8a: phones. x86_64: the emulator on this x64 PC (tests run there, ADR-0249).
    [ValidateSet('arm64-v8a', 'x86_64')]
    [string]$Abi = 'arm64-v8a',
    # Qt 6.12's own minimum (Android 9), as in Qt's official binaries. Libraries built for 28 run
    # on every later level, so the app's higher minimum (30, ANDROID_PLATFORM in CMakePresets.json,
    # ADR-0260) needs no rebuild. Don't raise it above the app's minimum.
    [string]$AndroidPlatform = 'android-28',
    [bool]$CleanBuildDirs = $true,
    # clang units are much lighter than MSVC's; 12 jobs fit in 32 GB.
    [int]$Jobs = 12
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'dev-shell-android.ps1')
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'qt-source.ps1')

$hostQt = Join-Path $Root "Qt\$Version\msvc2022_64"
if (-not (Test-Path "$hostQt\lib\cmake\Qt6\Qt6Config.cmake")) { throw "Host Qt $Version not found at $hostQt. Run tools\build-qt.ps1 first." }
foreach ($module in $Modules) {
    # Every module built for Android needs its host counterpart (its tools and CMake helpers).
    $hostMarker = Join-Path $Root "qt-build\$Version-dr\$module\.installed"
    if (-not (Test-Path $hostMarker)) { Write-Warning "Host module $module has no .installed marker at $hostMarker" }
}

$abiDir    = $Abi -replace '-', '_'
$srcRoot   = Join-Path $Root "qt-src\$Version"
$buildRoot = Join-Path $Root "qt-build\$Version-android_$abiDir"
$prefix    = Join-Path $Root "Qt\$Version\android_$abiDir"
New-Item -ItemType Directory -Force $srcRoot, $buildRoot, $prefix | Out-Null

$pinned = Get-PinnedQtHashes $Version

foreach ($module in $Modules) {
    $src   = Get-VerifiedQtSource $module $Version $srcRoot $pinned
    $build = Join-Path $buildRoot $module
    if (Test-Path (Join-Path $build '.installed')) { Write-Host "$module already installed, skipping"; continue }
    if (Test-Path $build) { Remove-Item -Recurse -Force $build }   # a half-built tree from a failed run
    New-Item -ItemType Directory -Force $build | Out-Null
    Push-Location $build
    try {
        if ($module -eq 'qtbase') {
            # Qt 6.12 builds its Java parts with Gradle and refuses to download during the build
            # (QT_ALLOW_DOWNLOAD stays OFF). Resolve the Gradle dependencies first, as a separate
            # step, into GRADLE_USER_HOME; tools/verify-gradle-cache.py then checks every artifact
            # against its repository's published checksum (docs/DEPENDENCIES.md).
            Write-Host "Resolving Qt's Gradle dependencies into $env:GRADLE_USER_HOME"
            cmake -E env "ANDROID_SDK_ROOT=$env:ANDROID_SDK_ROOT" cmake -DACTION_RESOLVE_GRADLE=ON "-DQT_ROOT_DIR=$src" `
                "-DGRADLE_PROJECT_DIR=$src/src/android/jar" -DGRADLE_BUILD_VARIANT=Release `
                "-DQT_ANDROID_SDK_BUILD_TOOLS_REVISION=$YtmAndroidBuildTools" -P "$src/cmake/QtSetupAndroid.cmake"
            if ($LASTEXITCODE) { throw "Gradle dependency resolution failed" }
            # Release-only: Android has no debug/release CRT split, so a Debug app links release Qt
            # (unlike MSVC). Same hardening choices as the desktop qtbase: no SQL, no OpenSSL (the
            # engine's curl is the HTTP stack; QtNetwork gets no TLS backend on Android), bundled
            # image/font/regex libs, no examples or tests. Qt autodetects and turns on
            # -fstack-protector-strong, -fstack-clash-protection, -z relro -z now,
            # -ftrivial-auto-var-init=pattern and libc++ hardening for this toolchain (see the
            # configure summary in the log). -confirm-license = the open-source LGPLv3 terms (ADR-0004).
            & "$src\configure.bat" -prefix $prefix -release -opensource -confirm-license `
                -nomake examples -nomake tests -no-openssl -no-feature-sql `
                -qt-zlib -qt-libpng -qt-libjpeg -qt-freetype -qt-harfbuzz -qt-pcre `
                -qt-host-path $hostQt `
                -android-sdk $env:ANDROID_SDK_ROOT -android-ndk $env:ANDROID_NDK_ROOT `
                -android-ndk-platform $AndroidPlatform -android-abis $Abi
        } else {
            & "$prefix\bin\qt-configure-module.bat" $src
        }
        if ($LASTEXITCODE) { throw "$module configure failed" }
        if ($Jobs -gt 0) { cmake --build . --parallel $Jobs } else { cmake --build . --parallel }
        if ($LASTEXITCODE) { throw "$module build failed" }
        cmake --install .
        if ($LASTEXITCODE) { throw "$module install failed" }
        Write-Host "== $module installed to $prefix"
    } finally { Pop-Location }
    if ($CleanBuildDirs) {
        Remove-Item -Recurse -Force $build
        New-Item -ItemType Directory -Force $build | Out-Null
    }
    New-Item -ItemType File (Join-Path $build '.installed') | Out-Null
}

Write-Host "Qt $Version for Android ($Abi) ready at $prefix. Set QT_ROOT_ANDROID=$prefix (dev-shell-android.ps1 does this automatically)."
