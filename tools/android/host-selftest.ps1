# The AndroidHost self-test on an emulator (ROADMAP 14.2.2, and the 14.1.3 user-CA test; ADR-0293):
#   1. makes a throwaway test CA and a server certificate for 10.0.2.2 (build\selftest\, Git's openssl);
#   2. installs that CA as a *user* CA on the emulator (adb root; the user store's cacerts-added);
#   3. starts selftest-tls-server.py on 127.0.0.1 (the emulator's 10.0.2.2) and sets a global HTTP
#      proxy setting so DefaultProxy has something to report (our curl ignores it: the self-test
#      never hands it to SystemProxy);
#   4. runs `am instrument -w .../.selftest.HostSelfTest` and saves its report and logcat; with
#      -PlayerFixture (a recorded base_<id>.js next to its base_<id>.pairs.json, from
#      `ytm-cli record-player`) the JS sandbox's signature/n-param checks run on it (14.1.6);
#   5. always removes the user CA, the proxy setting and the fixture, and returns adbd to non-root.
# Only emulators (AndroidEmulatorCommon.ps1); adb always gets -s. Nothing leaves the machine.
#   tools\android\host-selftest.ps1 -Serial emulator-5570 -Apk <debug apk> [-Out build\selftest] [-PlayerFixture <base_<id>.js>]
param(
    [string]$Serial = "",
    [string]$Apk = "",
    [string]$Out = "build/selftest",
    [int]$Port = 8443,
    [string]$PlayerFixture = ""
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'AndroidEmulatorCommon.ps1')
$serial = Resolve-YtmEmulatorSerial $Serial
Assert-YtmEmulatorDevice $serial
$pkg = 'com.unsignedhub.unrecorded'
New-Item -ItemType Directory -Force $Out | Out-Null
$out = (Resolve-Path $Out).Path
$openssl = 'C:\Program Files\Git\usr\bin\openssl.exe'
if (-not (Test-Path $openssl)) { $openssl = (Get-Command openssl -ErrorAction Stop).Source }

function Shell([string[]]$a) { Get-YtmAdbOutput $serial (@('shell') + $a) }
function Push([string]$from, [string]$to) {
    # adb push reports progress on stderr, which 'Stop' would treat as a failure.
    $previous = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try { Invoke-YtmAdb $serial @('push', $from, $to) 2>&1 | Out-Null } finally { $ErrorActionPreference = $previous }
    if ($LASTEXITCODE -ne 0) { throw "adb push $from failed" }
}
function Ssl([string[]]$a) {
    $previous = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try { & $openssl @a 2>&1 | Out-Null } finally { $ErrorActionPreference = $previous }
    if ($LASTEXITCODE -ne 0) { throw "openssl $($a -join ' ') failed" }
}

# 1. Test CA and server certificate (regenerated each run; valid two days).
$ca = Join-Path $out 'test-ca'
$srv = Join-Path $out 'server'
Set-Content -Path "$srv.ext" -Value "subjectAltName=IP:10.0.2.2,IP:127.0.0.1`nextendedKeyUsage=serverAuth" -Encoding ascii
Ssl @('req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '2', '-subj', '/CN=Unrecorded self-test user CA', '-keyout', "$ca.key", '-out', "$ca.pem",
      '-addext', 'basicConstraints=critical,CA:TRUE', '-addext', 'keyUsage=critical,keyCertSign')
Ssl @('req', '-newkey', 'rsa:2048', '-nodes', '-subj', '/CN=10.0.2.2', '-keyout', "$srv.key", '-out', "$srv.csr")
Ssl @('x509', '-req', '-in', "$srv.csr", '-CA', "$ca.pem", '-CAkey', "$ca.key", '-CAcreateserial', '-days', '2', '-extfile', "$srv.ext", '-out', "$srv.pem")
Ssl @('x509', '-in', "$ca.pem", '-outform', 'DER', '-out', "$ca.der")
$hash = (& $openssl x509 -subject_hash_old -noout -in "$ca.pem").Trim()
$userCaFile = "/data/misc/user/0/cacerts-added/$hash.0"

$server = $null
try {
    if ($Apk) { Invoke-YtmAdb $serial @('install', '-r', '-t', $Apk) | Out-Null; Write-Host "installed $Apk" }

    # 2. The user CA, the way Settings installs one (needs root on the Google APIs image).
    Invoke-YtmAdb $serial @('root') | Out-Null
    Invoke-YtmAdb $serial @('wait-for-device') | Out-Null
    Start-Sleep -Seconds 2
    Push "$ca.pem" '/data/local/tmp/ytm-user-ca.pem'
    Shell @('mkdir', '-p', '/data/misc/user/0/cacerts-added') | Out-Null
    Shell @('cp', '/data/local/tmp/ytm-user-ca.pem', $userCaFile) | Out-Null
    Shell @('chown', 'system:system', $userCaFile) | Out-Null
    Shell @('chmod', '644', $userCaFile) | Out-Null
    Shell @('restorecon', $userCaFile) | Out-Null
    Write-Host "user CA installed as $userCaFile"
    # The same certificate, as DER, where the app can read it.
    Push "$ca.der" '/data/local/tmp/ytm-user-ca.der'
    Shell @('am', 'force-stop', $pkg) | Out-Null
    Shell @('run-as', $pkg, 'cp', '/data/local/tmp/ytm-user-ca.der', 'files/selftest-user-ca.der') | Out-Null

    # The recorded player, where the app can read it (never committed: local/fixtures is gitignored).
    $playerArgs = @()
    if ($PlayerFixture) {
        $pairs = $PlayerFixture -replace '\.js$', '.pairs.json'
        if (-not (Test-Path $PlayerFixture) -or -not (Test-Path $pairs)) { throw "player fixture $PlayerFixture or $pairs missing" }
        Push $PlayerFixture '/data/local/tmp/ytm-player.js'
        Push $pairs '/data/local/tmp/ytm-player.pairs.json'
        Shell @('run-as', $pkg, 'cp', '/data/local/tmp/ytm-player.js', 'files/selftest-player.js') | Out-Null
        Shell @('run-as', $pkg, 'cp', '/data/local/tmp/ytm-player.pairs.json', 'files/selftest-player.pairs.json') | Out-Null
        $playerArgs = @('-e', 'playerJs', "/data/data/$pkg/files/selftest-player.js", '-e', 'playerPairs', "/data/data/$pkg/files/selftest-player.pairs.json")
    }

    # 3. The TLS server and a proxy setting.
    $server = Start-Process -FilePath python -ArgumentList @('-I', (Join-Path $PSScriptRoot 'selftest-tls-server.py'), $Port, "$srv.pem", "$srv.key") `
        -PassThru -WindowStyle Hidden -RedirectStandardError (Join-Path $out 'tls-server.log')
    Start-Sleep -Seconds 1
    Shell @('settings', 'put', 'global', 'http_proxy', '10.0.2.2:3128') | Out-Null

    # 4. The self-test.
    Invoke-YtmAdb $serial @('logcat', '-c') | Out-Null
    $instrument = @('am', 'instrument', '-w',
        '-e', 'userCa', "/data/data/$pkg/files/selftest-user-ca.der",
        '-e', 'tlsUrl', "https://10.0.2.2:$Port/",
        '-e', 'proxy', '10.0.2.2:3128') + $playerArgs + @("$pkg/.selftest.HostSelfTest")
    $report = Shell $instrument
    $utf8 = New-Object Text.UTF8Encoding $false
    [IO.File]::WriteAllText((Join-Path $out 'selftest-report.txt'), (($report -join "`n") + "`n"), $utf8)
    $log = Get-YtmAdbOutput $serial @('logcat', '-d', '-s', 'ytm.selftest:*', 'ytm.host:*', 'ytm.jni:*', 'ytm.jsbox:*', 'ytm.engine:*', 'AndroidRuntime:E', 'DEBUG:*')
    [IO.File]::WriteAllText((Join-Path $out 'selftest-logcat.txt'), (($log -join "`n") + "`n"), $utf8)
    $report | ForEach-Object { Write-Host $_ }
}
finally {
    # 5. Leave the emulator as we found it.
    $previous = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try {
        Shell @('settings', 'put', 'global', 'http_proxy', ':0') | Out-Null   # ":0" is how Android clears it
        Shell @('settings', 'delete', 'global', 'http_proxy') | Out-Null
        Shell @('rm', '-f', $userCaFile, '/data/local/tmp/ytm-user-ca.pem', '/data/local/tmp/ytm-user-ca.der', '/data/local/tmp/ytm-player.js', '/data/local/tmp/ytm-player.pairs.json') | Out-Null
        Shell @('run-as', $pkg, 'rm', '-f', 'files/selftest-user-ca.der', 'files/selftest-player.js', 'files/selftest-player.pairs.json') | Out-Null
        Invoke-YtmAdb $serial @('unroot') | Out-Null
        Invoke-YtmAdb $serial @('wait-for-device') | Out-Null
    } finally { $ErrorActionPreference = $previous }
    if ($server -and -not $server.HasExited) { Stop-Process -Id $server.Id -Force }
}
# With a stream result, am instrument -w prints the stream and not INSTRUMENTATION_CODE, so the
# report's own verdict decides: a last "RESULT ok" line and no FAIL line (a crash prints neither).
$text = $report -join "`n"
if ($text -notmatch '(?m)^RESULT ok\s*$' -or $text -match '(?m)^FAIL ' -or $text -match 'Process crashed') {
    Write-Host 'self-test FAILED'; exit 1
}
Write-Host 'self-test passed'
