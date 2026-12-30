# Runs a native Android test binary on the emulator and returns its exit code (ROADMAP 14.0.5,
# ADR-0249). It pushes the binary and every shared library it needs (its DT_NEEDED entries,
# found next to it, in -Lib folders or in the NDK, such as libc++_shared.so) to a fresh folder
# under /data/local/tmp, runs it there with LD_LIBRARY_PATH set, streams its stdout and stderr,
# deletes the folder, and exits with the binary's exit code.
#
#   tools\android\adb-run.ps1 [-Serial emulator-NNNN] [-Lib <dir or .so>]... [-File <path>]... [-Keep] <binary> [args...]
#
# Options come before the binary; everything after it goes to the binary unchanged, which is the
# calling convention of CMAKE_CROSSCOMPILING_EMULATOR (preset android-x64-debug), so ctest runs
# each test through this script. The serial is -Serial, else YTM_ANDROID_SERIAL, else the only
# running emulator. Only emulators: AndroidEmulatorCommon.ps1 refuses any other serial, and adb
# is never run without -s. -File pushes test data (files or folders) into the run folder.
# On the device: TMPDIR=<run>/tmp and YTM_TEST_HOME_ROOT=<run>/home (TestHomeGuard).
#
# Exit codes: the binary's own; 125 if this script failed before the binary ran.

# No param() block: PowerShell would read the binary's own options ("-s", "--gtest_filter=...")
# as parameters of this script.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'AndroidEmulatorCommon.ps1')

$serialArg = $null; $libPaths = @(); $dataPaths = @(); $keep = $false; $binary = $null; $binaryArgs = @()
for ($i = 0; $i -lt $args.Count; $i++) {
    $arg = [string]$args[$i]
    if ($binary) { $binaryArgs += $arg; continue }
    switch -Regex ($arg) {
        '^-Serial$' { $serialArg = $args[++$i]; continue }
        '^-Lib$'    { $libPaths += $args[++$i]; continue }
        '^-File$'   { $dataPaths += $args[++$i]; continue }
        '^-Keep$'   { $keep = $true; continue }
        '^-'        { Write-Host "adb-run: unknown option '$arg' before the binary."; exit 125 }
        default     { $binary = $arg }
    }
}
if (-not $binary) { Write-Host 'Usage: adb-run.ps1 [-Serial emulator-NNNN] [-Lib <dir|.so>]... [-File <path>]... [-Keep] <binary> [args...]'; exit 125 }

try {
    $binary = (Resolve-Path $binary).Path
    $serial = Resolve-YtmEmulatorSerial $serialArg
    Assert-YtmEmulatorDevice $serial

    # --- the libraries it needs, from its ELF dynamic section (NDK's llvm-readelf) ---
    $ndk = if ($env:ANDROID_NDK_ROOT) { $env:ANDROID_NDK_ROOT } else { Join-Path $YtmSdkRoot 'ndk\30.0.16248370' }
    $llvm = Join-Path $ndk 'toolchains\llvm\prebuilt\windows-x86_64'
    $readelf = Join-Path $llvm 'bin\llvm-readelf.exe'
    if (-not (Test-Path $readelf)) { throw "llvm-readelf not found in the NDK at $ndk (set ANDROID_NDK_ROOT)." }
    $machine = (& $readelf -h $binary | Select-String 'Machine:').Line
    $abi, $triple = switch -Regex ($machine) {
        'X86-64'  { 'x86_64', 'x86_64-linux-android' }
        'AArch64' { 'arm64-v8a', 'aarch64-linux-android' }
        default   { throw "Unsupported ELF machine in $binary ($machine)." }
    }
    $deviceAbis = (Get-YtmAdbOutput $serial @('shell', 'getprop', 'ro.product.cpu.abilist')) -split ','
    if ($deviceAbis -notcontains $abi) { throw "$binary is $abi; $serial runs $($deviceAbis -join ', ')." }

    $sysroot = Join-Path $llvm "sysroot\usr\lib\$triple"
    $searchDirs = @(Split-Path $binary)
    foreach ($lib in $libPaths) {
        $searchDirs += if (Test-Path $lib -PathType Container) { (Resolve-Path $lib).Path } else { Split-Path (Resolve-Path $lib).Path }
    }
    $searchDirs += $sysroot   # libc++_shared.so
    # Libraries the platform provides (the NDK's stub libraries for this ABI): never pushed.
    $systemLibs = @(Get-ChildItem $sysroot -Recurse -Filter '*.so' | Where-Object { $_.DirectoryName -ne $sysroot } | ForEach-Object Name | Sort-Object -Unique)

    $toPush = [ordered]@{}
    $queue = New-Object System.Collections.Queue
    $queue.Enqueue($binary)
    while ($queue.Count) {
        $elf = $queue.Dequeue()
        $needed = & $readelf -d $elf | Select-String '\(NEEDED\)' | ForEach-Object { if ($_.Line -match '\[(.+)\]') { $matches[1] } }
        foreach ($name in $needed) {
            if ($toPush.Contains($name) -or $systemLibs -contains $name) { continue }
            $found = $searchDirs | ForEach-Object { Join-Path $_ $name } | Where-Object { Test-Path $_ } | Select-Object -First 1
            if (-not $found) { throw "$name (needed by $(Split-Path $elf -Leaf)) not found in: $($searchDirs -join '; '). Pass -Lib <dir>." }
            $toPush[$name] = $found
            $queue.Enqueue($found)
        }
    }

    # --- push ---
    $runDir = "/data/local/tmp/ytm-run/$([IO.Path]::GetFileNameWithoutExtension($binary))-$([guid]::NewGuid().ToString('N').Substring(0, 8))"
    $null = Get-YtmAdbOutput $serial @('shell', 'mkdir', '-p', "$runDir/tmp", "$runDir/home")
    $files = @($binary) + @($toPush.Values) + @($dataPaths | ForEach-Object { (Resolve-Path $_).Path })
    $ErrorActionPreference = 'Continue'   # adb writes progress to stderr; judge by its exit code
    $pushOut = Invoke-YtmAdb $serial (@('push', '--sync') + $files + @("$runDir/")) 2>&1
    $pushCode = $LASTEXITCODE
    $ErrorActionPreference = 'Stop'
    if ($pushCode) { throw "adb push failed: $($pushOut | Out-String)" }
    Write-Host "adb-run: $serial ($abi) <- $(Split-Path $binary -Leaf)$(if ($toPush.Count) { ' + ' + ($toPush.Keys -join ', ') })"
} catch {
    Write-Host "adb-run: $($_.Exception.Message)"
    exit 125
}

# --- run ---
# One sh command line: every value single-quoted for the device's shell. adb's shell protocol
# (v2, every image from API 24) returns the remote exit code as adb's own.
function ConvertTo-ShQuoted([string]$Value) { return "'" + $Value.Replace("'", "'\''") + "'" }
$name = Split-Path $binary -Leaf
$remote = "cd $(ConvertTo-ShQuoted $runDir) && chmod 755 $(ConvertTo-ShQuoted $name) && " +
          "TMPDIR=$(ConvertTo-ShQuoted "$runDir/tmp") YTM_TEST_HOME_ROOT=$(ConvertTo-ShQuoted "$runDir/home") " +
          "LD_LIBRARY_PATH=$(ConvertTo-ShQuoted $runDir) ./$(ConvertTo-ShQuoted $name)"
foreach ($a in $binaryArgs) { $remote += ' ' + (ConvertTo-ShQuoted $a) }

# Start-Process with no redirection: adb inherits this process's stdout and stderr, so the
# binary's output streams through unchanged (to the console or to ctest) as it runs.
Assert-YtmEmulatorSerial $serial
$windowsArg = '"' + ($remote -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"'
$process = Start-Process -FilePath $YtmAdb -ArgumentList @('-s', $serial, 'shell', $windowsArg) -NoNewWindow -PassThru
$null = $process.Handle   # keeps the exit code readable after exit (a Start-Process quirk)
$process.WaitForExit()
$exitCode = $process.ExitCode

if (-not $keep) { $null = Get-YtmAdbOutput $serial @('shell', 'rm', '-rf', $runDir) }
else { Write-Host "adb-run: kept $runDir on $serial" }
exit $exitCode
