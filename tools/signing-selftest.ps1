# Self-test for the optional Authenticode pipeline (M9-47, ADR-0144): tools\signing.ps1,
# tools\sign-file.ps1 and the SignTool lines of tools\installer\Unrecorded.iss.
#
#   powershell -ExecutionPolicy Bypass -File tools\signing-selftest.ps1 [-SampleExe <unsigned exe>]
#              [-TimestampUrl <RFC 3161 url>] [-SkipInstaller]
#
# Works in a fresh temp folder with copies of an unsigned exe (default: a ytm-cli.exe from a
# build folder), a Microsoft-signed exe (the SDK's signtool.exe) and a text file. It checks the
# configuration errors, the dry run, that the verify step fails on unsigned and on tampered files,
# then signs for real with a throwaway self-signed code-signing certificate:
#   - created in Cert:\CurrentUser\My, exported to a temp PFX with a random password, and removed
#     from the store immediately (never added to Root or any trusted store);
#   - so the chain ends in an untrusted root: only this script passes -AllowUntrustedRoot, which
#     accepts exactly that chain error; package.ps1 never does and refuses UNRECORDED_SIGN_SELFTEST.
# With Inno Setup 7 installed it also compiles Unrecorded.iss with SignTool on and checks that
# the uninstaller and setup.exe went through sign-file.ps1 and that setup.exe is signed.
# Needs the network for the timestamp server. Leaves no certificate and no files behind.
param(
    [string]$SampleExe = '',
    [string]$TimestampUrl = 'http://timestamp.digicert.com',
    [switch]$SkipInstaller
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'signing.ps1')

$script:Failures = 0
function Check([bool]$Condition, [string]$What) {
    if ($Condition) { Write-Host "  ok    $What" } else { Write-Host "  FAIL  $What" -ForegroundColor Red; $script:Failures++ }
}
function Throws([scriptblock]$Block, [string]$Pattern, [string]$What) {
    try { & $Block | Out-Null; Check $false "$What (did not throw)" }
    catch { Check ($_.Exception.Message -match $Pattern) "$What ($($_.Exception.Message.Split("`n")[0]))" }
}

if (-not $SampleExe) {
    $SampleExe = @('build\win-debug\cli\ytm-cli.exe', 'build\win-release\cli\ytm-cli.exe') | ForEach-Object { Join-Path $Root $_ } |
        Where-Object { Test-Path $_ } | Select-Object -First 1
}
if (-not $SampleExe -or -not (Test-Path $SampleExe)) { throw 'no sample exe: build ytm-cli first or pass -SampleExe' }
if ((Get-AuthenticodeSignature -LiteralPath $SampleExe).Status -ne 'NotSigned') { throw "the sample must be unsigned: $SampleExe" }

$savedEnv = @{}
$names = 'UNRECORDED_SIGN_MODE', 'UNRECORDED_SIGN_CERT_THUMBPRINT', 'UNRECORDED_SIGN_PFX', 'UNRECORDED_SIGN_PFX_PASSWORD',
         'UNRECORDED_SIGN_DLIB', 'UNRECORDED_SIGN_METADATA', 'UNRECORDED_SIGN_TIMESTAMP_URL', 'UNRECORDED_SIGN_SELFTEST'
foreach ($n in $names) { $savedEnv[$n] = [Environment]::GetEnvironmentVariable($n); [Environment]::SetEnvironmentVariable($n, $null) }

$work = Join-Path ([IO.Path]::GetTempPath()) ("unrecorded-signing-selftest-" + [guid]::NewGuid().ToString('N'))
$dist = Join-Path $work 'dist'
$thumb = ''
try {
    New-Item -ItemType Directory -Force (Join-Path $dist 'plugins') | Out-Null
    $tool = Find-SignTool
    Write-Host "signtool: $tool (Microsoft-signed)"
    Copy-Item $SampleExe (Join-Path $dist 'Unrecorded.exe')
    Copy-Item $SampleExe (Join-Path $dist 'plugins\ourplugin.dll') # any PE, wherever it sits
    Copy-Item $tool (Join-Path $dist 'microsoft-signed.exe')
    Set-Content -LiteralPath (Join-Path $dist 'notes.txt') -Value 'not a PE'

    Write-Host 'configuration'
    Check ((Get-SigningConfig).Mode -eq 'none') 'default is off'
    Throws { Get-SigningConfig -Mode 'sha1' } 'unknown signing mode' 'unknown mode refused'
    Throws { Get-SigningConfig -Mode 'store' -Thumbprint 'xyz' } '40 hex digits' 'store needs a thumbprint'
    Throws { Get-SigningConfig -Mode 'store' -Thumbprint ('0' * 40) } 'no certificate' 'store needs the certificate'
    Throws { Get-SigningConfig -Mode 'pfx' -Pfx (Join-Path $work 'missing.pfx') } 'UNRECORDED_SIGN_PFX' 'pfx needs a file'
    Throws { Get-SigningConfig -Mode 'trusted-signing' } 'UNRECORDED_SIGN_DLIB' 'trusted-signing needs the dlib'
    Throws { Get-SigningConfig -Mode 'trusted-signing' -Dlib $SampleExe -Metadata $SampleExe } 'not Microsoft-signed' 'trusted-signing dlib must be Microsoft-signed'
    Throws { Get-SigningConfig -Mode 'pfx' -Pfx $SampleExe -TimestampUrl 'ftp://x' } 'UNRECORDED_SIGN_PFX_PASSWORD|bad timestamp' 'bad timestamp URL or missing password refused'

    Write-Host 'plan and verify on an unsigned folder'
    $plan = Get-SigningPlan -Dir $dist
    Check ($plan.Sign.Count -eq 2) 'two unsigned PEs to sign (exe and plugin dll)'
    Check ($plan.Keep.Count -eq 1 -and $plan.Keep[0] -like '*microsoft-signed.exe') 'Microsoft-signed file kept, never re-signed'
    Check (-not ($plan.Sign + $plan.Keep | Where-Object { $_ -like '*.txt' })) 'non-PE files ignored'
    Throws { Assert-DistSigned -Dir $dist } 'not signed' 'verify step fails on unsigned files'
    $dry = Invoke-DistSigning -Config ([pscustomobject]@{ Mode = 'pfx' }) -Dir $dist -DryRun
    Check ($dry.Sign.Count -eq 2 -and (Get-AuthenticodeSignature (Join-Path $dist 'Unrecorded.exe')).Status -eq 'NotSigned') 'dry run signs nothing'

    Write-Host 'throwaway certificate (temp PFX, removed from the store at once)'
    $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject 'CN=Unrecorded Signing Selftest (throwaway)' -CertStoreLocation 'Cert:\CurrentUser\My' `
        -KeyExportPolicy Exportable -KeyAlgorithm RSA -KeyLength 3072 -HashAlgorithm SHA256 -NotAfter (Get-Date).AddDays(1)
    $thumb = $cert.Thumbprint
    $password = [Convert]::ToBase64String((1..24 | ForEach-Object { [byte](Get-Random -Maximum 256) }))
    $pfx = Join-Path $work 'throwaway.pfx'
    Export-PfxCertificate -Cert "Cert:\CurrentUser\My\$thumb" -FilePath $pfx -Password (ConvertTo-SecureString $password -AsPlainText -Force) | Out-Null
    foreach ($store in 'My', 'CA', 'Root', 'TrustedPublisher') {
        Remove-Item -LiteralPath "Cert:\CurrentUser\$store\$thumb" -DeleteKey -ErrorAction SilentlyContinue
        Remove-Item -LiteralPath "Cert:\CurrentUser\$store\$thumb" -ErrorAction SilentlyContinue
    }
    Check (-not (Get-ChildItem Cert:\CurrentUser -Recurse | Where-Object { $_.PSObject.Properties.Name -contains 'Thumbprint' -and $_.Thumbprint -eq $thumb })) 'certificate no longer in any CurrentUser store'

    $env:UNRECORDED_SIGN_PFX_PASSWORD = $password
    $config = Get-SigningConfig -Mode 'pfx' -Pfx $pfx -TimestampUrl $TimestampUrl
    Check ($config.TimestampUrl -eq $TimestampUrl) 'timestamp URL taken'

    Write-Host 'sign and verify'
    Throws { Invoke-DistSigning -Config $config -Dir $dist } 'signature check failed' 'without -AllowUntrustedRoot the untrusted throwaway root fails verification'
    # The failed run above already signed the two files; start again from unsigned copies.
    Copy-Item -Force $SampleExe (Join-Path $dist 'Unrecorded.exe')
    Copy-Item -Force $SampleExe (Join-Path $dist 'plugins\ourplugin.dll')
    $signed = Invoke-DistSigning -Config $config -Dir $dist -AllowUntrustedRoot
    Check ($signed.Sign.Count -eq 2) 'signed the two unsigned PEs'
    $ours = Get-AuthenticodeSignature (Join-Path $dist 'Unrecorded.exe')
    Check ($ours.SignerCertificate.Thumbprint -eq $thumb) 'signed with the throwaway certificate'
    Check ($null -ne $ours.TimeStamperCertificate) 'RFC 3161 timestamp present'
    $ms = Get-AuthenticodeSignature (Join-Path $dist 'microsoft-signed.exe')
    Check ($ms.Status -eq 'Valid' -and $ms.SignerCertificate.Subject -match '(^|, )O=Microsoft Corporation(,|$)') 'Microsoft file still carries only Microsoft''s signature'
    $ErrorActionPreference = 'Continue' # signtool rightly rejects the untrusted root; only its digest line matters here
    $digest = & $tool verify /pa /v (Join-Path $dist 'Unrecorded.exe') 2>&1 | Out-String
    $ErrorActionPreference = 'Stop'
    Check ($digest -match 'Hash of file \(sha256\)') 'file digest is SHA-256'

    Write-Host 'tampering'
    $bytes = [IO.File]::ReadAllBytes((Join-Path $dist 'plugins\ourplugin.dll'))
    $bytes[0x400] = $bytes[0x400] -bxor 0xFF
    [IO.File]::WriteAllBytes((Join-Path $dist 'plugins\ourplugin.dll'), $bytes)
    Throws { Assert-DistSigned -Dir $dist -AllowUntrustedRoot } 'signature' 'verify step fails on a tampered file'
    Throws { Invoke-DistSigning -Config $config -Dir $dist -AllowUntrustedRoot } 'broken signature' 'a broken signature is refused, not re-signed'
    Copy-Item -Force $SampleExe (Join-Path $dist 'plugins\ourplugin.dll')

    Write-Host 'sign-file.ps1 (Inno Setup SignTool)'
    $ErrorActionPreference = 'Continue' # child processes write to stderr; exit codes are checked
    $powershell = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    $single = Join-Path $work 'single.exe'
    Copy-Item $SampleExe $single
    $env:UNRECORDED_SIGN_SELFTEST = '1'
    & $powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'sign-file.ps1') $single *> $null
    Check ($LASTEXITCODE -ne 0) 'sign-file.ps1 fails while signing is off'
    Export-SigningConfig $config
    $out = & $powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'sign-file.ps1') $single 2>&1 | Out-String
    Check ($LASTEXITCODE -eq 0) 'sign-file.ps1 signs and checks one file'
    Check ($out -notmatch [regex]::Escape($password)) 'the PFX password is never printed'
    Check ((Get-AuthenticodeSignature $single).SignerCertificate.Thumbprint -eq $thumb) 'sign-file.ps1 used the configured certificate'

    $iscc = "$env:LOCALAPPDATA\Programs\Inno Setup 7\ISCC.exe"
    if (-not $SkipInstaller -and (Test-Path $iscc)) {
        Write-Host 'Unrecorded.iss with SignTool on'
        Remove-Item -Force (Join-Path $dist 'microsoft-signed.exe'), (Join-Path $dist 'notes.txt')
        $isccArgs = @('/DAppVersion=0.0.0', "/DSourceDir=$dist", "/DOutputDir=$work", "/DRepoRoot=$Root") + (Get-IsccSignArguments)
        $log = & $iscc @isccArgs (Join-Path $Root 'tools\installer\Unrecorded.iss') 2>&1 | Out-String
        Check ($LASTEXITCODE -eq 0) 'ISCC compiled with SignTool'
        $runs = ([regex]::Matches($log, 'sign-file\.ps1')).Count
        Check ($runs -ge 2) "SignTool ran for the uninstaller and setup.exe ($runs runs)"
        Check ($log -notmatch [regex]::Escape($password)) 'the PFX password is not in ISCC''s output'
        $setup = Join-Path $work 'Unrecorded-0.0.0-setup.exe'
        Check ((Test-OurSignature -Path $setup -ExpectedSubject $ours.SignerCertificate.Subject -AllowUntrustedRoot) -eq '') 'setup.exe signed, timestamped, same subject'
        $env:UNRECORDED_SIGN_MODE = 'none'
        $log = & $iscc '/DAppVersion=0.0.0' "/DSourceDir=$dist" "/DOutputDir=$work" "/DRepoRoot=$Root" '/FUnsigned' (Join-Path $Root 'tools\installer\Unrecorded.iss') 2>&1 | Out-String
        Check ($LASTEXITCODE -eq 0 -and (Get-AuthenticodeSignature (Join-Path $work 'Unsigned.exe')).Status -eq 'NotSigned') 'without /DSign the installer stays unsigned (today''s flow)'
    } else {
        Write-Host 'Inno Setup 7 not found or -SkipInstaller: installer signing not exercised'
    }
} finally {
    if ($thumb) {
        foreach ($store in 'My', 'CA', 'Root', 'TrustedPublisher') {
            Remove-Item -LiteralPath "Cert:\CurrentUser\$store\$thumb" -DeleteKey -ErrorAction SilentlyContinue
            Remove-Item -LiteralPath "Cert:\CurrentUser\$store\$thumb" -ErrorAction SilentlyContinue
        }
    }
    foreach ($n in $names) { [Environment]::SetEnvironmentVariable($n, $savedEnv[$n]) }
    if (Test-Path $work) { Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue }
}
if ($script:Failures) { Write-Host "$($script:Failures) check(s) failed" -ForegroundColor Red; exit 1 }
Write-Host 'signing self-test passed'
