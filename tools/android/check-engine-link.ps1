# Links an Android build's libytm_engine.a into a throwaway shared library with
# --no-undefined, so a portable file that calls a platform function nobody implements for
# Android fails here instead of in the APK (Phase 14.1, docs/BUILD.md "Android engine build").
# Run after `. .\tools\dev-shell-android.ps1` and `cmake --build --preset android-debug --target ytm_engine`
# (or android-x64-debug: the ABI comes from the build folder's CMakeCache.txt).
param(
    # Build folder, relative to the repository or absolute.
    [string]$BuildDir = "build/android-debug",
    # The vcpkg tree the build used (VCPKG_INSTALLED_DIR); defaults to the preset's own.
    [string]$VcpkgInstalled = ""
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $env:ANDROID_NDK_ROOT) { throw "ANDROID_NDK_ROOT is not set: run . .\tools\dev-shell-android.ps1 first" }
if (-not [IO.Path]::IsPathRooted($BuildDir)) { $BuildDir = Join-Path $repo $BuildDir }
$engine = Join-Path $BuildDir "engine/libytm_engine.a"
if (-not (Test-Path $engine)) { throw "$engine not found: build the ytm_engine target first" }
if (-not $VcpkgInstalled) { $VcpkgInstalled = Join-Path $BuildDir "vcpkg_installed" }
$abi = 'arm64-v8a'
$cache = Join-Path $BuildDir "CMakeCache.txt"
if ((Test-Path $cache) -and ((Get-Content $cache) -match '^ANDROID_ABI:\w+=x86_64$')) { $abi = 'x86_64' }
$triplet = if ($abi -eq 'x86_64') { 'x64-android-ytm' } else { 'arm64-android-ytm' }
$target = if ($abi -eq 'x86_64') { 'x86_64-linux-android30' } else { 'aarch64-linux-android30' }
$lib = Join-Path $VcpkgInstalled "$triplet/debug/lib"
if (-not (Test-Path $lib)) { $lib = Join-Path $VcpkgInstalled "$triplet/lib" }
$curl = if (Test-Path (Join-Path $lib "libcurl-d.a")) { "-lcurl-d" } else { "-lcurl" }
$clang = Get-ChildItem "$env:ANDROID_NDK_ROOT/toolchains/llvm/prebuilt/*/bin/clang++.exe" | Select-Object -First 1
$out = Join-Path ([IO.Path]::GetTempPath()) "ytm-engine-linkcheck.so"
$log = & $clang.FullName "--target=$target" -shared -o $out "-Wl,--whole-archive" $engine "-Wl,--no-whole-archive" "-L$lib" `
    $curl -lnghttp2 -lssl -lcrypto -lbrotlidec -lbrotlicommon -lz -lsqlite3 -lqjs -lutf8proc -llog -landroid -lmediandk -static-libstdc++ `
    "-Wl,--no-undefined" "-Wl,--error-limit=0" 2>&1
$code = $LASTEXITCODE
Remove-Item $out -ErrorAction SilentlyContinue
if ($code -ne 0) {
    $log | Select-String "undefined symbol: (.*)" | ForEach-Object { $_.Matches[0].Groups[1].Value } | Sort-Object -Unique | ForEach-Object { Write-Host "undefined: $_" }
    $log | Select-Object -First 20 | ForEach-Object { Write-Host $_ }
    throw "libytm_engine.a does not link for Android (exit $code)"
}
Write-Host "libytm_engine.a links for Android ($abi, API 30) with no undefined symbols"
