# Builds Qt from the official open-source submodule tarballs, with only the modules the app
# needs, and verifies every download's SHA-256 against download.qt.io before extracting.
#
# Why build from source: aqtinstall 3.3.0 can't read the Qt 6.11+ Windows repo layout, and
# vcpkg's Qt (6.11.3) lacks CVE fixes that ship in 6.12.1. See docs/DEPENDENCIES.md and ADR-0010.
#
# Usage (from a normal PowerShell; the script loads the MSVC env itself):
#   powershell -ExecutionPolicy Bypass -File tools\build-qt.ps1 [-Version 6.12.1] [-Root C:\dev]

param(
    [string]$Version = '6.12.1',
    [string]$Root = 'C:\dev',
    [string[]]$Modules = @('qtbase', 'qtshadertools', 'qtsvg', 'qtimageformats', 'qtdeclarative'),
    # Delete each module's build tree once it's installed (they reach 30+ GB with debug info).
    [bool]$CleanBuildDirs = $true,
    # Parallel compile jobs. qtdeclarative's MSVC units can take 1-2 GB each; full core
    # count exhausted 32 GB RAM, so cap it (0 = let CMake decide).
    [int]$Jobs = 6
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'dev-shell.ps1')

. (Join-Path $PSScriptRoot 'qt-source.ps1')   # Get-VerifiedQtSource, shared with build-qt-android.ps1

$srcRoot    = Join-Path $Root "qt-src\$Version"
$buildRoot  = Join-Path $Root "qt-build\$Version-dr"
$prefix     = Join-Path $Root "Qt\$Version\msvc2022_64"
New-Item -ItemType Directory -Force $srcRoot, $buildRoot, $prefix | Out-Null

$pinned = Get-PinnedQtHashes $Version

foreach ($module in $Modules) {
    $src   = Get-VerifiedQtSource $module $Version $srcRoot $pinned
    $build = Join-Path $buildRoot $module
    if (Test-Path (Join-Path $build '.installed')) { Write-Host "$module already installed, skipping"; continue }
    New-Item -ItemType Directory -Force $build | Out-Null
    Push-Location $build
    try {
        if ($module -eq 'qtbase') {
            # Minimal, hardened qtbase: no SQL, no OpenSSL (Schannel only), system-independent
            # bundled libs, no examples/tests. -confirm-license = the open-source LGPLv3 terms (ADR-0004).
            # -debug-and-release is required: MSVC can't mix a debug-CRT app with release-CRT Qt
            # (std::wstring and other STL types change layout across the DLL boundary).
            & "$src\configure.bat" -prefix $prefix -debug-and-release -force-debug-info -opensource -confirm-license `
                -nomake examples -nomake tests -no-openssl -schannel -no-feature-sql `
                -qt-zlib -qt-libpng -qt-libjpeg -qt-freetype -qt-harfbuzz -qt-pcre
        } else {
            & "$prefix\bin\qt-configure-module.bat" $src
        }
        if ($LASTEXITCODE) { throw "$module configure failed" }
        if ($Jobs -gt 0) { cmake --build . --parallel $Jobs } else { cmake --build . --parallel }
        if ($LASTEXITCODE) { throw "$module build failed" }
        # Multi-config build: install every configuration it actually has. With -force-debug-info
        # Qt's pair is Debug + RelWithDebInfo, not Release, so read the names from the cache.
        $configLine = Select-String -Path (Join-Path $build 'CMakeCache.txt') -Pattern '^CMAKE_CONFIGURATION_TYPES:\w+=(.+)$' | Select-Object -First 1
        $configs = if ($configLine) { $configLine.Matches[0].Groups[1].Value -split ';' } else { @('Debug', 'RelWithDebInfo') }
        Write-Host "Installing configurations: $($configs -join ', ')"
        foreach ($config in $configs) {
            cmake --install . --config $config
            if ($LASTEXITCODE) { throw "$module install ($config) failed" }
        }
        Write-Host "== $module installed to $prefix"
    } finally { Pop-Location }
    if ($CleanBuildDirs) {
        Remove-Item -Recurse -Force $build
        New-Item -ItemType Directory -Force $build | Out-Null
    }
    New-Item -ItemType File (Join-Path $build '.installed') | Out-Null
}

Write-Host "Qt $Version ready at $prefix. Set QT_ROOT=$prefix (dev-shell.ps1 does this automatically)."
