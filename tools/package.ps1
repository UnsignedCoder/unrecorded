# Packages Unrecorded for release (9.10.1, 9.10.2; ADR-0080, ADR-0086). See docs/BUILD.md "Packaging".
#
#   powershell -ExecutionPolicy Bypass -File tools\package.ps1 [-SkipBuild] [-NoInstaller]
#                [-WebView2RuntimeDir <extracted Fixed Version runtime>] [-Iscc <path to ISCC.exe>]
#                [-Sign] [-SignMode store|pfx|trusted-signing] [-SignThumbprint <sha1>]
#                [-SignTimestampUrl <url>] [-SignDryRun] [-SkipCveCheck]
#
# 0. Known-vulnerability gate (tools\cve-check.ps1, on by default): every pin against OSV.dev plus
#    npm audit for the Jam server. Unreviewed advisories (not in docs\cve-allowlist.json) or a
#    check that couldn't run stop the packaging before the build. -SkipCveCheck bypasses it.
# 1. Configures win-release with YTM_RELEASE_BUILD=ON (plain version, no -dev+sha) and builds
#    ytm-desktop + ytm-jsbox.
# 2. Stages out\dist\Unrecorded\: the exe, the JS sandbox and its scripts, non-Qt runtime DLLs
#    (vcpkg) and the MSVC runtime (app-local), then windeployqt + qmlimportscanner with the M6
#    allowlist (same flags as app/CMakeLists.txt: imageformats qjpeg/qwebp/qsvg only, no
#    qmltooling, no translations, no software OpenGL).
# 3. Checks the folder: no PDBs, no debug Qt DLLs, no banned plugins, no qmltooling, no
#    absolute qt.conf, and every PE file is a release build.
# 3b. Optional Authenticode signing (M9-47, ADR-0144; off by default, tools\signing.ps1 lists the
#    UNRECORDED_SIGN_* variables): signs every unsigned PE in dist (ours, plus the unsigned Qt and
#    vcpkg builds), keeps files that already carry a valid signature (Microsoft's CRT and WebView2
#    loader), refuses broken signatures, then checks every PE is signed. ISCC signs the
#    uninstaller and setup.exe through tools\sign-file.ps1, and setup.exe is checked again.
# 4. Writes out\Unrecorded-<v>-symbols.zip (PDBs, never in dist), out\Unrecorded-<v>-portable.zip,
#    the Inno Setup installer out\Unrecorded-<v>-setup.exe, and out\SHA256SUMS. Earlier release
#    files in out\ are removed first, so SHA256SUMS lists every release file there.
#
# WebView2: the default is the system's Evergreen runtime (preinstalled on Windows 11, kept up
# to date by Microsoft). -WebView2RuntimeDir bundles a Fixed Version runtime instead (~200 MB,
# then every Edge security release needs a new app release; ADR-0034, ADR-0080). It must be
# Microsoft-signed; it lands in dist\WebView2Runtime, the only folder the engine accepts.
param(
    [switch]$SkipBuild,
    [switch]$NoInstaller,
    [string]$WebView2RuntimeDir = '',
    [string]$Iscc = '',
    # Signing (all optional; default off). -Sign uses UNRECORDED_SIGN_* from the environment;
    # -SignMode alone also turns it on. Secrets (the PFX password) only ever come from the environment.
    [switch]$Sign,
    [ValidateSet('', 'none', 'store', 'pfx', 'trusted-signing')][string]$SignMode = '',
    [string]$SignThumbprint = '',
    [string]$SignTimestampUrl = '',
    # Prints what would be signed or kept, then stops (no archives, no installer).
    [switch]$SignDryRun,
    # Skips the known-vulnerability gate (step 0); for offline packaging only.
    [switch]$SkipCveCheck
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
Set-Location $Root

# --- Signing configuration, checked before the long build (tools\signing.ps1) ---
. (Join-Path $PSScriptRoot 'signing.ps1')
if ($env:UNRECORDED_SIGN_SELFTEST) { throw 'UNRECORDED_SIGN_SELFTEST is for tools\signing-selftest.ps1 only: unset it' }
$signArgs = @{}
if ($SignMode) { $signArgs.Mode = $SignMode }
if ($SignThumbprint) { $signArgs.Thumbprint = $SignThumbprint }
if ($SignTimestampUrl) { $signArgs.TimestampUrl = $SignTimestampUrl }
$Signing = Get-SigningConfig @signArgs
if (($Sign -or $SignDryRun) -and $Signing.Mode -eq 'none') { throw '-Sign needs -SignMode or UNRECORDED_SIGN_MODE (store, pfx or trusted-signing)' }
$bSigning = $Signing.Mode -ne 'none'
if ($bSigning) {
    Export-SigningConfig $Signing # for ISCC's SignTool (tools\sign-file.ps1)
    $SignTool = Find-SignTool
    Write-Host "Authenticode signing: $($Signing.Mode), timestamps from $($Signing.TimestampUrl), $SignTool"
} else {
    Write-Host 'Authenticode signing: off (unsigned build; see docs/BUILD.md "Signing")'
}

# --- 0. Known-vulnerability gate, before the long build (docs/DEPENDENCIES.md "Automated CVE check") ---
if ($SkipCveCheck) {
    Write-Warning 'CVE check skipped (-SkipCveCheck): run tools\cve-check.ps1 before publishing this build'
} else {
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'cve-check.ps1') -Root $Root
    $cveExit = $LASTEXITCODE
    if ($cveExit -eq 1) { throw 'CVE check: unreviewed advisories match pinned versions (see the table above). Upgrade the pin, or review it and add it to docs\cve-allowlist.json with a reason' }
    if ($cveExit -ne 0) { throw "CVE check could not complete (exit $cveExit, see the errors above). Fix it, or pass -SkipCveCheck when packaging offline" }
}

# --- Version: the one source is project(VERSION) in CMakeLists.txt (9.10.5) ---
$cmakeText = Get-Content (Join-Path $Root 'CMakeLists.txt') -Raw
if ($cmakeText -notmatch 'project\(ytm_desktop\s+VERSION\s+(\d+\.\d+\.\d+)') { throw 'project(VERSION) not found in CMakeLists.txt' }
$Version = $Matches[1]
Write-Host "Packaging Unrecorded $Version"

$Build = Join-Path $Root 'build\win-release'
$Out = Join-Path $Root 'out'
$Dist = Join-Path $Out 'dist\Unrecorded'

# --- 1. Build ---
if (-not $SkipBuild) {
    . (Join-Path $PSScriptRoot 'dev-shell.ps1')
    $ErrorActionPreference = 'Continue' # cmake prints warnings on stderr
    cmake --preset win-release -DYTM_RELEASE_BUILD=ON -DYTM_BUILD_TESTS=OFF
    if ($LASTEXITCODE -ne 0) { throw "configure failed ($LASTEXITCODE)" }
    cmake --build --preset win-release --target ytm-desktop ytm-jsbox unrecorded-mcp
    if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }
    $ErrorActionPreference = 'Stop'
} elseif (-not $env:VCToolsRedistDir) {
    . (Join-Path $PSScriptRoot 'dev-shell.ps1')
}
$cache = Get-Content (Join-Path $Build 'CMakeCache.txt') -Raw
if ($cache -notmatch 'YTM_RELEASE_BUILD:BOOL=ON') { throw 'build\win-release was not configured with YTM_RELEASE_BUILD=ON (run without -SkipBuild)' }
$AppBin = Join-Path $Build 'app'
$Exe = Join-Path $AppBin 'Unrecorded.exe'
if (-not (Test-Path $Exe)) { throw "missing $Exe" }

# --- 2. Stage ---
if (Test-Path $Dist) { Remove-Item -Recurse -Force $Dist }
New-Item -ItemType Directory -Force $Dist | Out-Null
# unrecorded-mcp.exe (13.3) must sit next to Unrecorded.exe: each checks the other's image path and signer.
Copy-Item $Exe, (Join-Path $AppBin 'ytm-jsbox.exe'), (Join-Path $AppBin 'unrecorded-mcp.exe') $Dist
Copy-Item -Recurse (Join-Path $AppBin 'ejs') (Join-Path $Dist 'ejs')
# Runtime DLLs that vcpkg deployed next to the exe (curl, nghttp2, brotli, zlib, sqlite, FFmpeg,
# DXC for the RHI); Qt comes from windeployqt below.
Get-ChildItem $AppBin -Filter *.dll | Where-Object { $_.Name -notmatch '^Qt6' } | ForEach-Object { Copy-Item $_.FullName $Dist }
# MSVC runtime, app-local (a clean machine may not have the VC++ redistributable).
$crt = Get-ChildItem (Join-Path $env:VCToolsRedistDir 'x64') -Directory -Filter 'Microsoft.VC*.CRT' | Select-Object -First 1
if (-not $crt) { throw "MSVC CRT redist folder not found under $env:VCToolsRedistDir" }
Get-ChildItem $crt.FullName -Filter *.dll | ForEach-Object { Copy-Item $_.FullName $Dist }

# Qt6_DIR is <Qt>/lib/cmake/Qt6; windeployqt lives in <Qt>/bin.
if ($cache -notmatch 'Qt6_DIR:PATH=([^\r\n]+)') { throw 'Qt6_DIR not in the CMake cache (is QT_ROOT set?)' }
$qtBin = Join-Path (Split-Path (Split-Path (Split-Path $Matches[1]))) 'bin'
$windeployqt = Join-Path $qtBin 'windeployqt.exe'
if (-not (Test-Path $windeployqt)) { throw "windeployqt not found at $windeployqt" }
# Same allowlist as YTM_DEPLOY_EXCLUDES in app/CMakeLists.txt (M6). windeployqt runs
# qmlimportscanner over app/qml to find the QML modules the UI imports.
& $windeployqt --release --qmldir (Join-Path $Root 'app\qml') --no-translations --no-system-d3d-compiler --no-opengl-sw `
    --no-compiler-runtime --exclude-plugins qgif,qico,qtga,qtiff,qwbmp,qicns,qpdf --skip-plugin-types qmltooling `
    (Join-Path $Dist 'Unrecorded.exe')
if ($LASTEXITCODE -ne 0) { throw "windeployqt failed ($LASTEXITCODE)" }

if ($WebView2RuntimeDir) {
    $edge = Join-Path $WebView2RuntimeDir 'msedgewebview2.exe'
    $sig = Get-AuthenticodeSignature $edge
    if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -notmatch '(^|, )O=Microsoft Corporation(,|$)') { throw "WebView2 runtime is not Microsoft-signed: $($sig.Status)" }
    Copy-Item -Recurse $WebView2RuntimeDir (Join-Path $Dist 'WebView2Runtime')
    Write-Host "Bundled the Fixed Version WebView2 runtime from $WebView2RuntimeDir"
}

# --- 3. Check the staged folder ---
$problems = @()
$pdbs = Get-ChildItem -Recurse $Dist -Filter *.pdb
if ($pdbs) { $problems += "PDBs in dist: $($pdbs.Name -join ', ')" }
$banned = Get-ChildItem -Recurse $Dist -Include 'qgif*.dll', 'qico*.dll', 'qtga*.dll', 'qtiff*.dll', 'qwbmp*.dll', 'qicns*.dll', 'qpdf*.dll'
if ($banned) { $problems += "banned image plugins: $($banned.Name -join ', ')" }
$imageformats = Get-ChildItem (Join-Path $Dist 'imageformats') -Filter *.dll -ErrorAction SilentlyContinue | ForEach-Object { $_.BaseName }
foreach ($p in $imageformats) { if ($p -notin @('qjpeg', 'qwebp', 'qsvg')) { $problems += "unexpected image plugin $p" } }
if (Test-Path (Join-Path $Dist 'qmltooling')) { $problems += 'qmltooling deployed' }
$debugQt = Get-ChildItem -Recurse $Dist -Filter 'Qt6*d.dll' | Where-Object { Test-Path (Join-Path $_.DirectoryName ($_.Name -replace 'd\.dll$', '.dll')) }
if ($debugQt) { $problems += "debug Qt DLLs: $($debugQt.Name -join ', ')" }
foreach ($conf in Get-ChildItem -Recurse $Dist -Filter qt.conf) {
    $text = Get-Content $conf.FullName -Raw
    if ($text -match '(?im)^\s*\w+\s*=\s*([A-Za-z]:|\\\\|/)') { $problems += "absolute path in $($conf.FullName)" }
}
if ($problems) { throw "dist check failed:`n  $($problems -join "`n  ")" }
Write-Host 'dist check passed (no PDBs, imageformats allowlist, no qmltooling, no debug Qt, no absolute qt.conf)'

# The licence in plain text: the installer's licence page and the app folder show files verbatim, and the
# repository's LICENSE is Markdown. Generated from LICENSE every time, so they never drift. Every copy
# carries the terms (PolyForm "Notices"), so it also goes into dist (and so into the portable zip).
$LicenseText = Join-Path $Out 'LICENSE.txt'
& (Join-Path $Root 'tools\installer\license-to-text.ps1') -Source (Join-Path $Root 'LICENSE') -Destination $LicenseText
Copy-Item -Force $LicenseText (Join-Path $Dist 'LICENSE.txt')

# --- 3b. Authenticode (optional) ---
$SignedSubject = ''
if ($bSigning) {
    $plan = Invoke-DistSigning -Config $Signing -Dir $Dist -DryRun:$SignDryRun
    if ($SignDryRun) { Write-Host 'dry run: stopping before archives and the installer'; return }
    if (-not $plan.Sign) { throw 'nothing in dist needed signing: Unrecorded.exe should have been unsigned' }
    $SignedSubject = (Get-AuthenticodeSignature -LiteralPath (Join-Path $Dist 'Unrecorded.exe')).SignerCertificate.Subject
}

# --- 4. Archives, installer, checksums ---
$symbols = Join-Path $Out "Unrecorded-$Version-symbols.zip"
$portable = Join-Path $Out "Unrecorded-$Version-portable.zip"
# out\ holds one release: SHA256SUMS lists every release file in it. Files from an earlier run (an
# older version, or a setup.exe left behind by -NoInstaller) and the old SHA256SUMS go first, so a
# failed run leaves no checksum file that doesn't match.
Get-ChildItem -LiteralPath $Out -File | Where-Object { $_.Name -match '^Unrecorded-.+-(setup\.exe|portable\.zip|symbols\.zip)$|^SHA256SUMS$' } |
    ForEach-Object { Write-Host "removing the earlier $($_.Name)"; Remove-Item -LiteralPath $_.FullName -Force }
$pdbFiles = @('Unrecorded.pdb', 'ytm-jsbox.pdb', 'unrecorded-mcp.pdb') | ForEach-Object { Join-Path $AppBin $_ } | Where-Object { Test-Path $_ }
if ($pdbFiles) { Compress-Archive -Path $pdbFiles -DestinationPath $symbols }
Compress-Archive -Path $Dist -DestinationPath $portable

$artifacts = @($portable)
if (Test-Path $symbols) { $artifacts += $symbols }
if (-not $NoInstaller) {
    if (-not $Iscc) {
        $Iscc = @("$env:LOCALAPPDATA\Programs\Inno Setup 7\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 7\ISCC.exe", "$env:ProgramFiles\Inno Setup 7\ISCC.exe") |
            Where-Object { Test-Path $_ } | Select-Object -First 1
    }
    if (-not $Iscc) { throw 'ISCC.exe (Inno Setup 7) not found: install it (docs/DEPENDENCIES.md) or pass -NoInstaller' }
    # The compiler runs our script with the user's rights: make sure it is the signed original.
    $sig = Get-AuthenticodeSignature $Iscc
    if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -cne 'CN=Pyrsys B.V., O=Pyrsys B.V., S=Noord-Holland, C=NL') { throw "ISCC.exe signature check failed: $($sig.Status) $($sig.SignerCertificate.Subject)" }
    $isccArgs = @('/Q', "/DAppVersion=$Version", "/DSourceDir=$Dist", "/DOutputDir=$Out", "/DRepoRoot=$Root", "/DLicenseText=$LicenseText")
    if ($bSigning) { $isccArgs += Get-IsccSignArguments }
    & $Iscc @isccArgs (Join-Path $Root 'tools\installer\Unrecorded.iss')
    if ($LASTEXITCODE -ne 0) { throw "ISCC failed ($LASTEXITCODE)" }
    $setup = Join-Path $Out "Unrecorded-$Version-setup.exe"
    if ($bSigning) {
        $setupProblems = @(Get-SignedFileProblems -Files @($setup) -ExpectedSubject $SignedSubject)
        if ($setupProblems) { throw "installer signature check failed:`n  $($setupProblems -join "`n  ")" }
        Write-Host "installer signed by $SignedSubject"
    }
    $artifacts += $setup
}

$sums = $artifacts | ForEach-Object { '{0}  {1}' -f (Get-FileHash $_ -Algorithm SHA256).Hash.ToLowerInvariant(), (Split-Path $_ -Leaf) }
[IO.File]::WriteAllText((Join-Path $Out 'SHA256SUMS'), (($sums -join "`n") + "`n"), (New-Object Text.UTF8Encoding $false))
$artifacts + (Join-Path $Out 'SHA256SUMS') | ForEach-Object { '{0,10:N1} MB  {1}' -f ((Get-Item $_).Length / 1MB), $_ }
