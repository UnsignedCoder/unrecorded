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
    [string[]]$Modules = @('qtbase', 'qtshadertools', 'qtsvg', 'qtimageformats', 'qtdeclarative')
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'dev-shell.ps1')

$majorMinor = ($Version -split '\.')[0..1] -join '.'
$baseUrl    = "https://download.qt.io/official_releases/qt/$majorMinor/$Version/submodules"
$srcRoot    = Join-Path $Root "qt-src\$Version"
$buildRoot  = Join-Path $Root "qt-build\$Version"
$prefix     = Join-Path $Root "Qt\$Version\msvc2022_64"
New-Item -ItemType Directory -Force $srcRoot, $buildRoot, $prefix | Out-Null

function Get-VerifiedSource([string]$Module) {
    $file    = "$Module-everywhere-src-$Version.tar.xz"
    $archive = Join-Path $srcRoot $file
    $expected = ((Invoke-WebRequest "$baseUrl/$file.sha256" -UseBasicParsing).Content | Out-String).Trim().Split(' ')[0].ToLower()
    if ($expected -notmatch '^[0-9a-f]{64}$') { throw "Bad checksum file for $file" }

    if (-not (Test-Path $archive) -or (Get-FileHash $archive -Algorithm SHA256).Hash.ToLower() -ne $expected) {
        Write-Host "Downloading $file"
        Invoke-WebRequest "$baseUrl/$file" -OutFile $archive -UseBasicParsing
    }
    $actual = (Get-FileHash $archive -Algorithm SHA256).Hash.ToLower()
    if ($actual -ne $expected) { Remove-Item $archive; throw "SHA-256 MISMATCH for $file (expected $expected, got $actual). Aborting." }
    Write-Host "Verified $file  sha256=$actual"

    $dir = Join-Path $srcRoot "$Module-everywhere-src-$Version"
    if (-not (Test-Path $dir)) { tar -xf $archive -C $srcRoot; if ($LASTEXITCODE) { throw "extract failed: $file" } }
    return $dir
}

foreach ($module in $Modules) {
    $src   = Get-VerifiedSource $module
    $build = Join-Path $buildRoot $module
    if (Test-Path (Join-Path $build '.installed')) { Write-Host "$module already installed, skipping"; continue }
    New-Item -ItemType Directory -Force $build | Out-Null
    Push-Location $build
    try {
        if ($module -eq 'qtbase') {
            # Minimal, hardened qtbase: no SQL, no OpenSSL (Schannel only), system-independent
            # bundled libs, no examples/tests. -confirm-license = the open-source LGPLv3 terms (ADR-0004).
            & "$src\configure.bat" -prefix $prefix -release -force-debug-info -opensource -confirm-license `
                -nomake examples -nomake tests -no-openssl -schannel -no-feature-sql `
                -qt-zlib -qt-libpng -qt-libjpeg -qt-freetype -qt-harfbuzz -qt-pcre
        } else {
            & "$prefix\bin\qt-configure-module.bat" $src
        }
        if ($LASTEXITCODE) { throw "$module configure failed" }
        cmake --build . --parallel
        if ($LASTEXITCODE) { throw "$module build failed" }
        cmake --install .
        if ($LASTEXITCODE) { throw "$module install failed" }
        New-Item -ItemType File (Join-Path $build '.installed') | Out-Null
        Write-Host "== $module installed to $prefix"
    } finally { Pop-Location }
}

Write-Host "Qt $Version ready at $prefix. Set QT_ROOT=$prefix (dev-shell.ps1 does this automatically)."
