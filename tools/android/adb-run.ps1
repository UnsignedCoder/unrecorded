# Runs a native Android test binary on the emulator and returns its exit code (ROADMAP 14.0.5,
# ADR-0249). It pushes the binary and every shared library it needs (its DT_NEEDED entries,
# found next to it, in -Lib folders or in the NDK, such as libc++_shared.so) to a folder under
# /data/local/tmp, runs it there with LD_LIBRARY_PATH set, streams its stdout and stderr, and
# exits with the binary's exit code.
#
#   tools\android\adb-run.ps1 [-Serial emulator-NNNN] [-Lib <dir or .so>]... [-File <path>]...
#                             [-Env NAME=VALUE]... [-Keep] [-Fresh] <binary> [args...]
#
# Options come before the binary; everything after it goes to the binary unchanged, which is the
# calling convention of CMAKE_CROSSCOMPILING_EMULATOR (preset android-x64-debug), so ctest runs
# each test through this script. The serial is -Serial, else YTM_ANDROID_SERIAL, else the only
# running emulator. Only emulators: AndroidEmulatorCommon.ps1 refuses any other serial, and adb
# is never run without -s. -File pushes test data (files or folders) next to the binary.
#
# Where it runs (14.1.9): ctest runs every gtest case as its own process, and pushing a debug test
# binary with its data for each of a thousand cases would take hours. So the binary, its libraries
# and its -File data live in a cache folder per host binary,
# /data/local/tmp/ytm-run/cache/<name>-<hash of its host path>, refreshed only when a stamp of
# their sizes and times changes. The binary runs with that folder as its working directory, and
# each run gets fresh scratch folders /data/local/tmp/ytm-run/runs/<name>-<id>/{tmp,home} (TMPDIR
# and YTM_TEST_HOME_ROOT, see tests/common/TestHomeGuard.cpp), deleted afterwards unless -Keep.
# -Fresh pushes into a new folder of its own instead, deleted afterwards (the old behaviour).
#
# Environment for the device: -Env NAME=VALUE, and the host variable YTM_ANDROID_ENV
# ("NAME=VALUE;NAME=VALUE"). Extra data from the host variable YTM_ANDROID_PUSH ("path;path"),
# like -File. tools/android/jam-conformance.ps1 uses both. @HOME@ and @TMP@ in -Env values and in
# the binary's arguments become this run's scratch home and tmp folders. A binary argument
# --gtest_output=json:<host path> (or xml:) is written on the device and pulled to that host path
# afterwards: gtest_discover_tests (DISCOVERY_MODE PRE_TEST) passes one.
#
# Exit codes: the binary's own; 125 if this script failed before the binary ran.

# No param() block: PowerShell would read the binary's own options ("-s", "--gtest_filter=...")
# as parameters of this script.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'AndroidEmulatorCommon.ps1')

$serialArg = $null; $libPaths = @(); $dataPaths = @(); $envPairs = @(); $keep = $false; $fresh = $false; $binary = $null; $binaryArgs = @()
for ($i = 0; $i -lt $args.Count; $i++) {
    $arg = [string]$args[$i]
    if ($binary) { $binaryArgs += $arg; continue }
    switch -Regex ($arg) {
        '^-Serial$' { $serialArg = $args[++$i]; continue }
        '^-Lib$'    { $libPaths += $args[++$i]; continue }
        '^-File$'   { $dataPaths += $args[++$i]; continue }
        '^-Env$'    { $envPairs += [string]$args[++$i]; continue }
        '^-Keep$'   { $keep = $true; continue }
        '^-Fresh$'  { $fresh = $true; continue }
        '^-'        { Write-Host "adb-run: unknown option '$arg' before the binary."; exit 125 }
        default     { $binary = $arg }
    }
}
if (-not $binary) { Write-Host 'Usage: adb-run.ps1 [-Serial emulator-NNNN] [-Lib <dir|.so>]... [-File <path>]... [-Env NAME=VALUE]... [-Keep] [-Fresh] <binary> [args...]'; exit 125 }
if ($env:YTM_ANDROID_PUSH) { $dataPaths += @($env:YTM_ANDROID_PUSH -split ';' | Where-Object { $_ }) }
if ($env:YTM_ANDROID_ENV) { $envPairs += @($env:YTM_ANDROID_ENV -split ';' | Where-Object { $_ }) }

function ConvertTo-ShQuoted([string]$Value) { return "'" + $Value.Replace("'", "'\''") + "'" }

try {
    $binary = (Resolve-Path $binary).Path
    $serial = Resolve-YtmEmulatorSerial $serialArg
    Assert-YtmEmulatorDevice $serial
    foreach ($pair in $envPairs) {
        if ($pair -notmatch '^[A-Za-z_][A-Za-z0-9_]*=[^\r\n]*$') { throw "-Env wants NAME=VALUE on one line, got '$pair'." }
    }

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

    # --- where: the cache folder for this binary, or a fresh one ---
    $baseName = [IO.Path]::GetFileNameWithoutExtension($binary)
    $runId = "$baseName-$([guid]::NewGuid().ToString('N').Substring(0, 8))"
    $files = @($binary) + @($toPush.Values) + @($dataPaths | ForEach-Object { (Resolve-Path $_).Path })
    if ($fresh) {
        $homeDir = "/data/local/tmp/ytm-run/$runId"
        $scratch = $homeDir
    } else {
        $sha = [Security.Cryptography.SHA256]::Create()
        $pathHash = -join ($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($binary.ToLowerInvariant())) | Select-Object -First 4 | ForEach-Object { $_.ToString('x2') })
        $homeDir = "/data/local/tmp/ytm-run/cache/$baseName-$pathHash"
        $scratch = "/data/local/tmp/ytm-run/runs/$runId"
        # The stamp: every pushed file's path, size and write time (folders: their files').
        $stampLines = foreach ($f in $files) {
            Get-ChildItem -LiteralPath $f -Recurse -File -Force -ErrorAction SilentlyContinue | ForEach-Object { "$($_.FullName)|$($_.Length)|$($_.LastWriteTimeUtc.Ticks)" }
        }
        $stamp = -join ($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes(($stampLines | Sort-Object) -join "`n")) | ForEach-Object { $_.ToString('x2') })
    }
    $null = Get-YtmAdbOutput $serial @('shell', 'mkdir', '-p', $homeDir, "$scratch/tmp", "$scratch/home")
    $upToDate = (-not $fresh) -and ((Get-YtmAdbOutput $serial @('shell', 'cat', "$homeDir/.ytm-stamp")) -eq $stamp)
    if (-not $upToDate) {
        $ErrorActionPreference = 'Continue'   # adb writes progress to stderr; judge by its exit code
        # adb's sync protocol sometimes drops mid-push under load ("protocol fault", "failed to
        # read copy response"); --sync makes a retry cheap, it skips what already arrived.
        for ($attempt = 1; $attempt -le 3; $attempt++) {
            $pushOut = Invoke-YtmAdb $serial (@('push', '--sync') + $files + @("$homeDir/")) 2>&1
            $pushCode = $LASTEXITCODE
            if (-not $pushCode) { break }
            Start-Sleep -Seconds (2 * $attempt)
        }
        $ErrorActionPreference = 'Stop'
        if ($pushCode) { throw "adb push failed: $($pushOut | Out-String)" }
        if (-not $fresh) { $null = Get-YtmAdbOutput $serial @('shell', "echo $stamp > $(ConvertTo-ShQuoted "$homeDir/.ytm-stamp")") }
        Write-Host "adb-run: $serial ($abi) <- $(Split-Path $binary -Leaf)$(if ($toPush.Count) { ' + ' + ($toPush.Keys -join ', ') })"
    }
} catch {
    Write-Host "adb-run: $($_.Exception.Message)"
    exit 125
}

# --- @HOME@ and @TMP@ in -Env values and the binary's arguments: this run's scratch folders ---
$envPairs = @($envPairs | ForEach-Object { $_.Replace('@HOME@', "$scratch/home").Replace('@TMP@', "$scratch/tmp") })
$binaryArgs = @($binaryArgs | ForEach-Object { $_.Replace('@HOME@', "$scratch/home").Replace('@TMP@', "$scratch/tmp") })

# --- gtest output files: written on the device, pulled back afterwards ---
$pulls = @()
for ($i = 0; $i -lt $binaryArgs.Count; $i++) {
    if ($binaryArgs[$i] -match '^--gtest_output=(json|xml):(.+)$') {
        $devicePath = "$scratch/gtest-output-$i.$($matches[1])"
        $pulls += @{ Device = $devicePath; Host = $matches[2] }
        $binaryArgs[$i] = "--gtest_output=$($matches[1]):$devicePath"
    }
}

# --- run ---
# One sh command line: every value single-quoted for the device's shell. adb's shell protocol
# (v2, every image from API 24) returns the remote exit code as adb's own.
$name = Split-Path $binary -Leaf
$remote = "cd $(ConvertTo-ShQuoted $homeDir) && chmod 755 $(ConvertTo-ShQuoted $name) && " +
          "TMPDIR=$(ConvertTo-ShQuoted "$scratch/tmp") YTM_TEST_HOME_ROOT=$(ConvertTo-ShQuoted "$scratch/home") " +
          "LD_LIBRARY_PATH=$(ConvertTo-ShQuoted $homeDir) "
foreach ($pair in $envPairs) {
    $eq = $pair.IndexOf('=')
    $remote += "$($pair.Substring(0, $eq))=$(ConvertTo-ShQuoted $pair.Substring($eq + 1)) "
}
$remote += "./$(ConvertTo-ShQuoted $name)"
foreach ($a in $binaryArgs) { $remote += ' ' + (ConvertTo-ShQuoted $a) }

# Start-Process with no redirection: adb inherits this process's stdout and stderr, so the
# binary's output streams through unchanged (to the console or to ctest) as it runs.
Assert-YtmEmulatorSerial $serial
$windowsArg = '"' + ($remote -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"'
$process = Start-Process -FilePath $YtmAdb -ArgumentList @('-s', $serial, 'shell', $windowsArg) -NoNewWindow -PassThru
$null = $process.Handle   # keeps the exit code readable after exit (a Start-Process quirk)
$process.WaitForExit()
$exitCode = $process.ExitCode

foreach ($pull in $pulls) {
    $hostDir = Split-Path $pull.Host
    if ($hostDir -and -not (Test-Path $hostDir)) { New-Item -ItemType Directory -Force $hostDir | Out-Null }
    $ErrorActionPreference = 'Continue'
    $null = Invoke-YtmAdb $serial @('pull', $pull.Device, $pull.Host) 2>&1
    $ErrorActionPreference = 'Stop'
}

if (-not $keep) { $null = Get-YtmAdbOutput $serial @('shell', 'rm', '-rf', $scratch) }
else { Write-Host "adb-run: kept $scratch on $serial" }
exit $exitCode
