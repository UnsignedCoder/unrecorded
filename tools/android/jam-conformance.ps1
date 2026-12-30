# Runs the Jam transport conformance suite (JamTransportConformance, ADR-0275) on the emulator
# against the conformance server on this PC (ROADMAP 14.1.9). On Windows the test process starts
# node itself (tests/engine/Jam/NodeScriptProcess.cpp); an Android test process can't, so this
# script does it for the emulator run:
#
#   1. starts node tests/engine/Jam/ws-conformance-server.mjs (127.0.0.1, ephemeral ports, its own
#      CA per run) and reads its first line;
#   2. adb reverse tcp:<port> tcp:<port> for its plain and TLS ports, so the emulator reaches it
#      as 127.0.0.1 too (plain http/ws is allowed on loopback only);
#   3. hands the line to the test on the device: YTM_ANDROID_PUSH pushes the file next to the
#      binary and YTM_ANDROID_ENV sets YTM_JAM_CONFORMANCE_SERVER to its name (adb-run.ps1);
#   4. runs the suite with ctest (labels live and jam excluded), then removes the reverse
#      forwards and stops node (it exits when its stdin closes).
#
#   tools\android\jam-conformance.ps1 -BuildDir <android-x64-debug build> [-Serial emulator-NNNN]
#
# Only emulators (AndroidEmulatorCommon.ps1). Nothing here leaves 127.0.0.1. Needs node on PATH
# and ctest on PATH (tools\dev-shell-android.ps1).

param(
    [Parameter(Mandatory)] [string]$BuildDir,
    [string]$Serial,
    # Extra ctest arguments, e.g. @('--repeat', 'until-fail:3').
    [string[]]$CtestArgs = @()
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'AndroidEmulatorCommon.ps1')
$repo = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent

$serial = Resolve-YtmEmulatorSerial $Serial
Assert-YtmEmulatorDevice $serial
$node = (Get-Command node -ErrorAction SilentlyContinue).Source
if (-not $node) { throw 'node is not on PATH.' }
$ctest = (Get-Command ctest -ErrorAction SilentlyContinue).Source
if (-not $ctest) { throw 'ctest is not on PATH (dot-source tools\dev-shell-android.ps1 first).' }

$work = Join-Path ([IO.Path]::GetTempPath()) "ytm-jam-conformance-$PID"
New-Item -ItemType Directory -Force $work | Out-Null
$infoFile = Join-Path $work 'jam-conformance-server.json'

$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = $node
$psi.Arguments = '"' + (Join-Path $repo 'tests\engine\Jam\ws-conformance-server.mjs') + '"'
$psi.UseShellExecute = $false
$psi.RedirectStandardInput = $true
$psi.RedirectStandardOutput = $true
$psi.CreateNoWindow = $true
$server = [System.Diagnostics.Process]::Start($psi)
$forwarded = @()
$exitCode = 1
try {
    $read = $server.StandardOutput.ReadLineAsync()
    if (-not $read.Wait(15000) -or -not $read.Result) { throw 'the conformance server printed nothing within 15 s.' }
    $line = $read.Result
    $info = $line | ConvertFrom-Json
    if ($info.event -ne 'listening') { throw "unexpected first line from the server: $($line.Substring(0, [Math]::Min(200, $line.Length)))" }
    [IO.File]::WriteAllText($infoFile, $line + "`n", (New-Object Text.UTF8Encoding $false))
    # Keep draining its stdout so it never blocks on a full pipe.
    $null = $server.StandardOutput.ReadToEndAsync()

    foreach ($port in @($info.port, $info.tlsPort)) {
        $null = Invoke-YtmAdb $serial @('reverse', "tcp:$port", "tcp:$port")
        if ($LASTEXITCODE) { throw "adb reverse tcp:$port failed." }
        $forwarded += $port
    }
    Write-Host "jam-conformance: server on 127.0.0.1:$($info.port) (TLS $($info.tlsPort)), reversed into $serial"

    $env:YTM_ANDROID_SERIAL = $serial
    $env:YTM_ANDROID_PUSH = $infoFile
    $env:YTM_ANDROID_ENV = 'YTM_JAM_CONFORMANCE_SERVER=jam-conformance-server.json'
    & $ctest --test-dir $BuildDir -R 'JamTransportConformance' -LE 'live|jam' --output-on-failure @CtestArgs
    $exitCode = $LASTEXITCODE
} finally {
    Remove-Item Env:YTM_ANDROID_PUSH, Env:YTM_ANDROID_ENV -ErrorAction SilentlyContinue
    foreach ($port in $forwarded) { $null = Get-YtmAdbOutput $serial @('reverse', '--remove', "tcp:$port") }
    try { $server.StandardInput.Close() } catch { }
    if (-not $server.WaitForExit(5000)) { $server.Kill() }
    Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
}
exit $exitCode
