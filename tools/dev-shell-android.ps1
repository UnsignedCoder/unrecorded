# Android cross-build environment (ROADMAP 14.0). Usage, in a fresh PowerShell:
#   . .\tools\dev-shell-android.ps1
#   cmake --preset android-debug ; cmake --build --preset android-debug
# See docs/BUILD.md "Android". It does NOT load MSVC (vcvars): the Android build compiles only
# with the NDK's clang, and host tools come from the desktop Qt (QT_HOST_PATH).
#
# Every pin below is recorded in docs/DEPENDENCIES.md ("Android toolchain"). The script checks
# that what is installed is exactly the pinned version and warns otherwise.

$callerErrorPreference = $ErrorActionPreference
$ErrorActionPreference = 'Stop'

# --- pins (Qt 6.12 "Supported Configurations" for Android, docs/DEPENDENCIES.md) ---
$YtmAndroidNdkVersion     = '30.0.16248370'   # r30, the NDK Qt 6.12's own Android binaries are built with
$YtmAndroidBuildTools     = '37.0.0'
$YtmAndroidPlatform       = 'android-37.0'    # compileSdk (Qt 6.12 default QT_ANDROID_API_USED_FOR_JAVA)
$YtmAndroidMinApi         = '30'              # app minimum, Android 11 (ADR-0260); Qt 6.12's own is 28
$YtmJdkVersion            = '21.0.13.1'
$YtmQtVersion             = '6.12.1'
# Emulator and its x86_64 Google APIs images (tools/android/emulator.ps1, ADR-0249): the oldest
# and the newest API level the app supports.
$YtmEmulatorVersion       = '37.3.10'
$YtmSystemImages          = [ordered]@{
    '30' = @{ Package = 'system-images;android-30;google_apis;x86_64';   Revision = '16' }
    '37' = @{ Package = 'system-images;android-37.0;google_apis;x86_64'; Revision = '8' }
}

$sdk = if ($env:YTM_ANDROID_SDK_ROOT) { $env:YTM_ANDROID_SDK_ROOT } else { Join-Path $env:LOCALAPPDATA 'Android\Sdk' }
$ndk = Join-Path $sdk "ndk\$YtmAndroidNdkVersion"
$jdk = if ($env:YTM_JDK_ROOT) { $env:YTM_JDK_ROOT } else { Join-Path $env:LOCALAPPDATA 'Programs\Temurin\jdk-21.0.13.1+2' }

function Get-SourceProperty([string]$Dir, [string]$Key) {
    $file = Join-Path $Dir 'source.properties'
    if (-not (Test-Path $file)) { return $null }
    $line = Get-Content $file | Where-Object { $_ -match "^$([regex]::Escape($Key))\s*=\s*(.+)$" } | Select-Object -First 1
    if ($line -and $line -match '=\s*(.+)$') { return $matches[1].Trim() }
    return $null
}

if (-not (Test-Path $sdk)) { throw "Android SDK not found at $sdk (set YTM_ANDROID_SDK_ROOT). See docs/BUILD.md 'Android'." }
$ndkRev = Get-SourceProperty $ndk 'Pkg.Revision'
if ($ndkRev -ne $YtmAndroidNdkVersion) { throw "NDK $YtmAndroidNdkVersion not found at $ndk. Install it: sdkmanager `"ndk;$YtmAndroidNdkVersion`"" }
$btRev = Get-SourceProperty (Join-Path $sdk "build-tools\$YtmAndroidBuildTools") 'Pkg.Revision'
if ($btRev -ne $YtmAndroidBuildTools) { Write-Warning "build-tools $YtmAndroidBuildTools missing: sdkmanager `"build-tools;$YtmAndroidBuildTools`"" }
if (-not (Test-Path (Join-Path $sdk "platforms\$YtmAndroidPlatform\android.jar"))) { Write-Warning "SDK platform $YtmAndroidPlatform missing: sdkmanager `"platforms;$YtmAndroidPlatform`"" }
$emuRev = Get-SourceProperty (Join-Path $sdk 'emulator') 'Pkg.Revision'
if ($emuRev -ne $YtmEmulatorVersion) { Write-Warning "emulator $YtmEmulatorVersion not installed (found '$emuRev'): sdkmanager --channel=0 emulator" }
foreach ($img in $YtmSystemImages.Values) {
    # The revision sdkmanager recorded from Google's manifest (package.xml): the API 37.0 r8 zip
    # still says Pkg.Revision=7 in its own source.properties.
    $imgXml = Join-Path $sdk (($img.Package -replace ';', '\') + '\package.xml')
    $imgRev = if (Test-Path $imgXml) { ([xml](Get-Content $imgXml -Raw)).SelectSingleNode("//*[local-name()='localPackage']/*[local-name()='revision']/*[local-name()='major']").InnerText } else { $null }
    if ($imgRev -ne $img.Revision) { Write-Warning "$($img.Package) r$($img.Revision) not installed (found '$imgRev'): sdkmanager --channel=0 `"$($img.Package)`"" }
}

# JDK: Temurin, Authenticode-signed by the Eclipse Foundation (checked, not trusted by path alone).
$java = Join-Path $jdk 'bin\java.exe'
if (-not (Test-Path $java)) { throw "JDK 21 not found at $jdk (set YTM_JDK_ROOT)." }
$jdkRelease = Get-Content (Join-Path $jdk 'release') -Raw
if ($jdkRelease -notmatch "JAVA_VERSION=`"$([regex]::Escape($YtmJdkVersion))`"") { Write-Warning "JDK at $jdk is not $YtmJdkVersion." }
$sig = Get-AuthenticodeSignature $java
if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -notlike 'CN=Eclipse Foundation,*') {
    Write-Warning "java.exe signature is not a valid Eclipse Foundation signature ($($sig.Status)). Do not build until resolved."
}

$env:ANDROID_SDK_ROOT = $sdk
$env:ANDROID_HOME     = $sdk
$env:ANDROID_NDK_ROOT = $ndk
$env:ANDROID_NDK_HOME = $ndk          # vcpkg's android toolchain reads this one
$env:JAVA_HOME        = $jdk
$env:YTM_ANDROID_MIN_API = $YtmAndroidMinApi
# A Gradle home for this project only: the Gradle distribution (SHA-256 pinned in Qt's wrapper)
# and every Maven artifact Qt and androiddeployqt resolve land here, apart from any other
# Android project on the machine, so tools/verify-gradle-cache.py can audit exactly our set.
if (-not $env:GRADLE_USER_HOME) { $env:GRADLE_USER_HOME = 'C:\dev\gradle' }

# CMake/Ninja: the same Visual Studio-bundled copies dev-shell.ps1 uses (no MSVC environment).
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vsPath = if (Test-Path $vswhere) { & $vswhere -latest -products * -property installationPath } else { $null }
$vsCMake = if ($vsPath) { Join-Path $vsPath 'Common7\IDE\CommonExtensions\Microsoft\CMake' } else { $null }
$clion   = Join-Path $env:LOCALAPPDATA 'Programs\CLion\bin'
$toolDirs = @("$jdk\bin", "$sdk\build-tools\$YtmAndroidBuildTools", "$sdk\platform-tools")
foreach ($dir in @("$vsCMake\CMake\bin", "$vsCMake\Ninja", "$clion\cmake\win\x64\bin", "$clion\ninja\win\x64")) {
    if ($vsCMake -and (Test-Path $dir)) { $toolDirs += $dir }
}
# A MinGW gcc on PATH must never be picked up as a host or target compiler: drop it.
$cleanPath = ($env:PATH -split ';' | Where-Object { $_ -and $_ -notmatch '(?i)mingw' }) -join ';'
$env:PATH = (($toolDirs | Where-Object { Test-Path $_ }) -join ';') + ';' + $cleanPath

# vcpkg: the pinned, audited clone (same checks as dev-shell.ps1).
$pinnedVcpkg = if ($env:YTM_VCPKG_ROOT) { $env:YTM_VCPKG_ROOT } else { 'C:\dev\vcpkg' }
if (Test-Path "$pinnedVcpkg\vcpkg.exe") {
    $env:VCPKG_ROOT = $pinnedVcpkg
    $manifest = Get-Content (Join-Path (Split-Path $PSScriptRoot -Parent) 'vcpkg.json') -Raw | ConvertFrom-Json
    $head = (git -C $pinnedVcpkg rev-parse HEAD 2>$null)
    if ($head -ne $manifest.'builtin-baseline') {
        Write-Warning "vcpkg at $pinnedVcpkg is on $head, expected the audited baseline $($manifest.'builtin-baseline')."
    }
    $vsig = Get-AuthenticodeSignature "$pinnedVcpkg\vcpkg.exe"
    if ($vsig.Status -ne 'Valid' -or $vsig.SignerCertificate.Subject -cne 'CN=Microsoft Corporation, O=Microsoft Corporation, L=Redmond, S=Washington, C=US') {
        Write-Warning "vcpkg.exe signature is not a valid Microsoft signature ($($vsig.Status)). Do not build until resolved."
    }
}
else { Write-Warning "Pinned vcpkg not found at $pinnedVcpkg. See docs/BUILD.md" }

# Qt: the desktop build supplies the host tools (moc, rcc, qmlcachegen, qsb, androiddeployqt);
# the Android build (tools/build-qt-android.ps1) is what the app links.
if (-not $env:QT_HOST_PATH)   { $env:QT_HOST_PATH   = "C:\dev\Qt\$YtmQtVersion\msvc2022_64" }
if (-not $env:QT_ROOT_ANDROID) { $env:QT_ROOT_ANDROID = "C:\dev\Qt\$YtmQtVersion\android_arm64_v8a" }
# The x86_64 build is for the emulator (preset android-x64-debug, ADR-0249).
if (-not $env:QT_ROOT_ANDROID_X86_64) { $env:QT_ROOT_ANDROID_X86_64 = "C:\dev\Qt\$YtmQtVersion\android_x86_64" }
# Forward slashes: the presets pass these into CMake, and vcpkg's find_package wrapper re-parses
# its arguments, so a backslash path ("C:\dev\...") fails with "Invalid character escape '\d'".
$env:QT_HOST_PATH    = $env:QT_HOST_PATH.Replace('\', '/')
$env:QT_ROOT_ANDROID = $env:QT_ROOT_ANDROID.Replace('\', '/')
$env:QT_ROOT_ANDROID_X86_64 = $env:QT_ROOT_ANDROID_X86_64.Replace('\', '/')
if (-not (Test-Path "$env:QT_HOST_PATH\bin\androiddeployqt.exe")) { Write-Warning "Host Qt at $env:QT_HOST_PATH has no androiddeployqt (run tools\build-qt.ps1)." }
if (-not (Test-Path "$env:QT_ROOT_ANDROID\lib\cmake\Qt6\Qt6Config.cmake")) { Write-Warning "Qt for Android not built yet at $env:QT_ROOT_ANDROID (run tools\build-qt-android.ps1)." }
if (-not (Test-Path "$env:QT_ROOT_ANDROID_X86_64\lib\cmake\Qt6\Qt6Config.cmake")) { Write-Warning "Qt for Android x86_64 (emulator) not built yet at $env:QT_ROOT_ANDROID_X86_64 (run tools\build-qt-android.ps1 -Abi x86_64)." }

Write-Host "Android SDK: $sdk  NDK: $ndkRev  build-tools: $btRev  minSdk: $YtmAndroidMinApi"
Write-Host "JDK: $YtmJdkVersion ($jdk)"
if (Get-Command cmake -ErrorAction SilentlyContinue) { Write-Host "CMake: $((cmake --version | Select-Object -First 1))  Ninja: $(ninja --version)" }
Write-Host "VCPKG_ROOT=$env:VCPKG_ROOT  QT_HOST_PATH=$env:QT_HOST_PATH  QT_ROOT_ANDROID=$env:QT_ROOT_ANDROID  QT_ROOT_ANDROID_X86_64=$env:QT_ROOT_ANDROID_X86_64"
$ErrorActionPreference = $callerErrorPreference
