# Loads the MSVC x64 build environment (vcvars64) into the current PowerShell session
# and puts CMake/Ninja on PATH. Usage:  . .\tools\dev-shell.ps1
# See docs/BUILD.md.

# This script is dot-sourced, so restore the caller's error preference at the end.
# Leaking 'Stop' turns every native-tool stderr line (e.g. a CMake warning) into a fatal error.
$callerErrorPreference = $ErrorActionPreference
$ErrorActionPreference = 'Stop'

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) { throw "MSVC x64 toolset not found (install VS Build Tools with the C++ workload)." }

$vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
# Run vcvars in cmd, dump the resulting environment, and import it here.
cmd /c "`"$vcvars`" >nul 2>&1 && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($matches[1])" -Value $matches[2] }
}

# Prefer the CMake/Ninja that ship with Visual Studio; fall back to CLion's bundled ones.
$vsCMake = Join-Path $vsPath 'Common7\IDE\CommonExtensions\Microsoft\CMake'
$clion   = Join-Path $env:LOCALAPPDATA 'Programs\CLion\bin'
foreach ($dir in @("$vsCMake\CMake\bin", "$vsCMake\Ninja", "$clion\cmake\win\x64\bin", "$clion\ninja\win\x64")) {
    if (Test-Path $dir) { $env:PATH = "$dir;$env:PATH" }
}

# vcvars points VCPKG_ROOT at Visual Studio's bundled vcpkg. Override it with our pinned,
# audited clone (docs/DEPENDENCIES.md). YTM_VCPKG_ROOT can relocate it.
$pinnedVcpkg = if ($env:YTM_VCPKG_ROOT) { $env:YTM_VCPKG_ROOT } else { 'C:\dev\vcpkg' }
if (Test-Path "$pinnedVcpkg\vcpkg.exe") {
    $env:VCPKG_ROOT = $pinnedVcpkg
    # The clone must sit at the audited commit (vcpkg.json builtin-baseline); a moved
    # checkout would silently change which port versions and scripts get used.
    $manifest = Get-Content (Join-Path (Split-Path $PSScriptRoot -Parent) 'vcpkg.json') -Raw | ConvertFrom-Json
    $head = (git -C $pinnedVcpkg rev-parse HEAD 2>$null)
    if ($head -ne $manifest.'builtin-baseline') {
        Write-Warning "vcpkg at $pinnedVcpkg is on $head, expected the audited baseline $($manifest.'builtin-baseline'). Run: git -C $pinnedVcpkg checkout $($manifest.'builtin-baseline')"
    }
    $sig = Get-AuthenticodeSignature "$pinnedVcpkg\vcpkg.exe"
    if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -cne 'CN=Microsoft Corporation, O=Microsoft Corporation, L=Redmond, S=Washington, C=US') {
        Write-Warning "vcpkg.exe signature is not a valid Microsoft signature ($($sig.Status)). Do not build until resolved."
    }
}
else { Write-Warning "Pinned vcpkg not found at $pinnedVcpkg. See docs/BUILD.md" }

if (-not $env:QT_ROOT -and (Test-Path 'C:\dev\Qt\6.12.1\msvc2022_64')) { $env:QT_ROOT = 'C:\dev\Qt\6.12.1\msvc2022_64' }

# Node for the Jam server only (server/jam): the pinned LTS (M10-19), ahead of any system Node.
# Verified install: docs/DEPENDENCIES.md (Node.js). The app and engine never use Node.
$pinnedNode = 'C:\dev\node-26.13.1'
if (Test-Path "$pinnedNode\node.exe") { $env:PATH = "$pinnedNode;$env:PATH" }
else { Write-Warning "Pinned Node 26.13.1 not found at $pinnedNode (only needed for server/jam). See docs/DEPENDENCIES.md" }

Write-Host "MSVC: $(Split-Path (Get-Command cl).Source -Parent)"
Write-Host "CMake: $((cmake --version | Select-Object -First 1))  Ninja: $(ninja --version)"
Write-Host "VCPKG_ROOT=$env:VCPKG_ROOT  QT_ROOT=$env:QT_ROOT"
if (Get-Command node -ErrorAction SilentlyContinue) { Write-Host "Node: $(node --version) ($(Split-Path (Get-Command node).Source -Parent))" }
$ErrorActionPreference = $callerErrorPreference
