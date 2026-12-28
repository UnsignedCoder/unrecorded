# Sets up a Fixed Version WebView2 runtime for dev builds (ADR-0034).
#
#   .\tools\webview2-fixed.ps1 -Cab D:\path\Microsoft.WebView2.FixedVersionRuntime.<ver>.x64.cab
#   .\tools\webview2-fixed.ps1            # re-link an already extracted runtime into the build dirs
#
# Every step fails closed:
#   1. The CAB must carry a valid Authenticode signature from Microsoft Corporation.
#   2. It is extracted into its own new folder under local\webview2-fixed\ (gitignored).
#   3. Every .exe/.dll inside must be validly signed by Microsoft (Widevine's CDM by Google).
#   4. AppContainer SIDs get read/execute, which Chromium's sandboxed processes need outside
#      Program Files.
#   5. A junction named WebView2Runtime is created next to each built executable. The engine
#      only ever looks there (engine/Public/Auth/WebView2Runtime.h) and re-checks the signature.
param([string]$Cab, [string]$Preset = 'win-debug')
$ErrorActionPreference = 'Stop'
$Root = Resolve-Path "$PSScriptRoot\.."
$Store = Join-Path $Root 'local\webview2-fixed'

function Test-Signer([string]$Path, [string[]]$Allowed) {
    $sig = Get-AuthenticodeSignature $Path
    if ($sig.Status -ne 'Valid') { return $false }
    foreach ($org in $Allowed) { if ($sig.SignerCertificate.Subject -match "(^|, )O=$([regex]::Escape($org))(,|$)") { return $true } }
    return $false
}

if ($Cab) {
    if (-not (Test-Signer $Cab @('Microsoft Corporation'))) { throw "The CAB is not validly signed by Microsoft Corporation: $Cab" }
    $name = [IO.Path]::GetFileNameWithoutExtension($Cab)
    if ($name -notmatch '^Microsoft\.WebView2\.FixedVersionRuntime\.(\d+\.\d+\.\d+\.\d+)\.x64$') { throw "Unexpected CAB name: $name" }
    $target = Join-Path $Store $name
    if (Test-Path $target) { throw "$target already exists; delete it first to re-extract" }
    $staging = Join-Path $Store ('.staging-' + [guid]::NewGuid())
    New-Item -ItemType Directory $staging | Out-Null
    expand.exe $Cab -F:* $staging | Out-Null
    $inner = Join-Path $staging $name
    if (-not (Test-Path (Join-Path $inner 'msedgewebview2.exe'))) { throw 'msedgewebview2.exe not found in the CAB' }
    Move-Item $inner $target
    Remove-Item $staging -Recurse -Force
}

$runtime = Get-ChildItem $Store -Directory -Filter 'Microsoft.WebView2.FixedVersionRuntime.*.x64' -ErrorAction SilentlyContinue |
    Sort-Object { [version]($_.Name -replace '^Microsoft\.WebView2\.FixedVersionRuntime\.|\.x64$', '') } | Select-Object -Last 1
if (-not $runtime) { throw "No runtime under $Store. Pass -Cab <path to the Fixed Version CAB>." }

$unsigned = Get-ChildItem $runtime.FullName -Recurse -File -Include *.exe, *.dll |
    Where-Object { -not (Test-Signer $_.FullName @('Microsoft Corporation', 'Google LLC')) -or ($_.Name -ne 'widevinecdm.dll' -and -not (Test-Signer $_.FullName @('Microsoft Corporation'))) }
if ($unsigned) { throw "Unexpected signer on: $($unsigned.Name -join ', ')" }

icacls $runtime.FullName /grant '*S-1-15-2-1:(OI)(CI)(RX)' '*S-1-15-2-2:(OI)(CI)(RX)' /Q | Out-Null

$build = Join-Path $Root "build\$Preset"
foreach ($dir in 'app', 'cli', 'tests') {
    $exeDir = Join-Path $build $dir
    if (-not (Test-Path $exeDir)) { continue }
    $link = Join-Path $exeDir 'WebView2Runtime'
    if (Test-Path $link) { (Get-Item $link).Delete() }
    New-Item -ItemType Junction -Path $link -Target $runtime.FullName | Out-Null
    Write-Host "linked $link"
}
Write-Host "WebView2 runtime $($runtime.Name -replace '^Microsoft\.WebView2\.FixedVersionRuntime\.|\.x64$', '') ready"
