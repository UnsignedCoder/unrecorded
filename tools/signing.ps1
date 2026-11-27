# Optional Authenticode signing for the release package (M9-47, ADR-0144). Dot-source it:
#     . tools\signing.ps1
# package.ps1 uses it when signing is on, tools\sign-file.ps1 (Inno Setup's SignTool) uses it for
# the installer and the uninstaller, and tools\signing-selftest.ps1 tests it. Off by default.
#
# Configuration (parameters of package.ps1 override these environment variables):
#   UNRECORDED_SIGN_MODE             none (default) | store | pfx | trusted-signing
#   UNRECORDED_SIGN_CERT_THUMBPRINT  store: SHA-1 thumbprint of the certificate in Cert:\CurrentUser\My
#                                    (a hardware token's certificate is propagated there by its driver)
#   UNRECORDED_SIGN_PFX              pfx: path to a .pfx (self-signed tests or legacy keys only: public
#                                    CAs can't issue exportable code-signing keys since 2023-06-01)
#   UNRECORDED_SIGN_PFX_PASSWORD     pfx: its password. Never printed; signtool gets it on its command line,
#                                    which other processes of the same user can read while it runs.
#   UNRECORDED_SIGN_DLIB             trusted-signing: path to Azure.CodeSigning.Dlib.dll (x64)
#   UNRECORDED_SIGN_METADATA         trusted-signing: metadata.json (Endpoint, CodeSigningAccountName,
#                                    CertificateProfileName)
#   UNRECORDED_SIGN_TIMESTAMP_URL    RFC 3161 server (default: DigiCert, or Microsoft's for trusted-signing)
#   UNRECORDED_SIGNTOOL              optional explicit signtool.exe (still must be Microsoft-signed)
#
# Every signature is SHA-256 with an RFC 3161 SHA-256 timestamp (/fd SHA256 /tr <url> /td SHA256).

# tools\ (this file's folder), captured while it is dot-sourced.
$script:SigningToolsDir = $PSScriptRoot

$script:DefaultTimestampUrl = 'http://timestamp.digicert.com'
$script:TrustedSigningTimestampUrl = 'http://timestamp.acs.microsoft.com'

# True for a file that starts with the PE "MZ" signature (exe, dll, Qt/QML plugins, ...).
function Test-PortableExecutable {
    param([Parameter(Mandatory)][string]$Path)
    $stream = [IO.File]::OpenRead($Path)
    try {
        $head = New-Object byte[] 2
        return ($stream.Read($head, 0, 2) -eq 2) -and $head[0] -eq 0x4D -and $head[1] -eq 0x5A
    } finally {
        $stream.Dispose()
    }
}

# Throws unless File carries a valid Authenticode signature from Microsoft Corporation.
function Assert-MicrosoftSigned {
    param([Parameter(Mandatory)][string]$Path, [string]$What = 'file')
    $sig = Get-AuthenticodeSignature -LiteralPath $Path
    if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -notmatch '(^|, )O=Microsoft Corporation(,|$)') {
        throw "$What is not Microsoft-signed ($($sig.Status)): $Path"
    }
}

# The newest Windows SDK signtool.exe (x64), checked to be Microsoft-signed before use.
function Find-SignTool {
    $explicit = $env:UNRECORDED_SIGNTOOL
    if ($explicit) {
        if (-not (Test-Path -LiteralPath $explicit -PathType Leaf)) { throw "UNRECORDED_SIGNTOOL not found: $explicit" }
        $tool = (Resolve-Path -LiteralPath $explicit).Path
    } else {
        $kits = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\bin'
        $candidates = Get-ChildItem -Path (Join-Path $kits '*\x64\signtool.exe') -ErrorAction SilentlyContinue |
            Where-Object { $_.Directory.Parent.Name -match '^\d+(\.\d+){3}$' } |
            Sort-Object { [version]$_.Directory.Parent.Name } -Descending
        if (-not $candidates) { throw 'signtool.exe not found: install the Windows 10/11 SDK (Signing Tools for Desktop Apps)' }
        $tool = @($candidates)[0].FullName
    }
    Assert-MicrosoftSigned -Path $tool -What 'signtool.exe'
    return $tool
}

# Reads and checks the signing configuration. Mode 'none' means signing is off (the default).
function Get-SigningConfig {
    param(
        [string]$Mode = $env:UNRECORDED_SIGN_MODE,
        [string]$Thumbprint = $env:UNRECORDED_SIGN_CERT_THUMBPRINT,
        [string]$Pfx = $env:UNRECORDED_SIGN_PFX,
        [string]$Dlib = $env:UNRECORDED_SIGN_DLIB,
        [string]$Metadata = $env:UNRECORDED_SIGN_METADATA,
        [string]$TimestampUrl = $env:UNRECORDED_SIGN_TIMESTAMP_URL
    )
    if (-not $Mode) { $Mode = 'none' }
    $Mode = $Mode.ToLowerInvariant()
    if ($Mode -notin @('none', 'store', 'pfx', 'trusted-signing')) { throw "unknown signing mode '$Mode' (none, store, pfx, trusted-signing)" }
    $config = [ordered]@{ Mode = $Mode; Thumbprint = ''; Pfx = ''; Dlib = ''; Metadata = ''; TimestampUrl = '' }
    if ($Mode -eq 'none') { return [pscustomobject]$config }

    switch ($Mode) {
        'store' {
            $clean = ($Thumbprint -replace '\s', '').ToUpperInvariant()
            if ($clean -notmatch '^[0-9A-F]{40}$') { throw 'store mode needs UNRECORDED_SIGN_CERT_THUMBPRINT (40 hex digits)' }
            $cert = Get-Item -LiteralPath "Cert:\CurrentUser\My\$clean" -ErrorAction SilentlyContinue
            if (-not $cert) { throw "no certificate $clean in Cert:\CurrentUser\My" }
            if (-not $cert.HasPrivateKey) { throw "certificate $clean has no private key here (is the token plugged in?)" }
            $config.Thumbprint = $clean
        }
        'pfx' {
            if (-not $Pfx -or -not (Test-Path -LiteralPath $Pfx -PathType Leaf)) { throw 'pfx mode needs UNRECORDED_SIGN_PFX pointing at a .pfx file' }
            if ($null -eq $env:UNRECORDED_SIGN_PFX_PASSWORD) { throw 'pfx mode needs UNRECORDED_SIGN_PFX_PASSWORD (may be empty, must be set)' }
            $config.Pfx = (Resolve-Path -LiteralPath $Pfx).Path
        }
        'trusted-signing' {
            if (-not $Dlib -or -not (Test-Path -LiteralPath $Dlib -PathType Leaf)) { throw 'trusted-signing mode needs UNRECORDED_SIGN_DLIB (Azure.CodeSigning.Dlib.dll, x64)' }
            if (-not $Metadata -or -not (Test-Path -LiteralPath $Metadata -PathType Leaf)) { throw 'trusted-signing mode needs UNRECORDED_SIGN_METADATA (metadata.json)' }
            # The dlib runs inside signtool with our credentials: it must be Microsoft's.
            Assert-MicrosoftSigned -Path $Dlib -What 'Azure.CodeSigning.Dlib.dll'
            $meta = Get-Content -LiteralPath $Metadata -Raw | ConvertFrom-Json
            foreach ($key in 'Endpoint', 'CodeSigningAccountName', 'CertificateProfileName') {
                if (-not ($meta.PSObject.Properties.Name -contains $key) -or -not $meta.$key) { throw "metadata.json lacks $key" }
            }
            if ($meta.Endpoint -notmatch '^https://[a-z0-9-]+\.codesigning\.azure\.net/?$') { throw "metadata.json Endpoint is not an Azure code signing endpoint: $($meta.Endpoint)" }
            $config.Dlib = (Resolve-Path -LiteralPath $Dlib).Path
            $config.Metadata = (Resolve-Path -LiteralPath $Metadata).Path
        }
    }
    if ($TimestampUrl) {
        if ($TimestampUrl -notmatch '^https?://[^\s"]+$') { throw "bad timestamp URL: $TimestampUrl" }
        $config.TimestampUrl = $TimestampUrl
    } elseif ($Mode -eq 'trusted-signing') {
        $config.TimestampUrl = $script:TrustedSigningTimestampUrl
    } else {
        $config.TimestampUrl = $script:DefaultTimestampUrl
    }
    return [pscustomobject]$config
}

# Puts a resolved configuration into the environment, for child processes (ISCC -> sign-file.ps1).
function Export-SigningConfig {
    param([Parameter(Mandatory)]$Config)
    $env:UNRECORDED_SIGN_MODE = $Config.Mode
    $env:UNRECORDED_SIGN_CERT_THUMBPRINT = $Config.Thumbprint
    $env:UNRECORDED_SIGN_PFX = $Config.Pfx
    $env:UNRECORDED_SIGN_DLIB = $Config.Dlib
    $env:UNRECORDED_SIGN_METADATA = $Config.Metadata
    $env:UNRECORDED_SIGN_TIMESTAMP_URL = $Config.TimestampUrl
}

# ISCC arguments that turn on SignTool in Unrecorded.iss: /DSign=1 and the "unrecorded" sign
# tool, which runs tools\sign-file.ps1 on each file ($q = a quote, $f = the quoted file). The
# configuration reaches sign-file.ps1 through the environment (Export-SigningConfig), so no
# secret is on ISCC's command line. PowerShell is called by its full System32 path.
function Get-IsccSignArguments {
    $powershell = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    $signFile = Join-Path $script:SigningToolsDir 'sign-file.ps1'
    return @('/DSign=1', "/Sunrecorded=`$q$powershell`$q -NoProfile -NonInteractive -ExecutionPolicy Bypass -File `$q$signFile`$q `$f")
}

# Signs Files (one signtool run per 32 files). Throws on any failure. The PFX password is never printed.
function Invoke-SignFiles {
    param([Parameter(Mandatory)]$Config, [Parameter(Mandatory)][string]$SignTool, [Parameter(Mandatory)][string[]]$Files)
    if ($Config.Mode -eq 'none') { throw 'signing is off' }
    $ErrorActionPreference = 'Continue' # signtool writes to stderr; its exit code decides
    $common = @('sign', '/fd', 'SHA256', '/tr', $Config.TimestampUrl, '/td', 'SHA256')
    $shown = $common.Clone()
    switch ($Config.Mode) {
        'store' { $common += @('/s', 'My', '/sha1', $Config.Thumbprint); $shown += @('/s', 'My', '/sha1', $Config.Thumbprint) }
        'pfx' { $common += @('/f', $Config.Pfx, '/p', $env:UNRECORDED_SIGN_PFX_PASSWORD); $shown += @('/f', $Config.Pfx, '/p', '********') }
        'trusted-signing' { $common += @('/dlib', $Config.Dlib, '/dmdf', $Config.Metadata); $shown += @('/dlib', $Config.Dlib, '/dmdf', $Config.Metadata) }
    }
    for ($i = 0; $i -lt $Files.Count; $i += 32) {
        $batch = @($Files[$i..([Math]::Min($i + 31, $Files.Count - 1))])
        Write-Host ("signtool {0} <{1} file(s)>" -f ($shown -join ' '), $batch.Count)
        $output = & $SignTool @common @batch 2>&1
        if ($LASTEXITCODE -ne 0) {
            # signtool's output names files and errors, never the password.
            throw "signtool sign failed ($LASTEXITCODE):`n$($output -join "`n")"
        }
    }
}

# Sorts the PE files under Dir: 'Sign' (unsigned: ours and unsigned third-party builds),
# 'Keep' (already validly signed by anyone, e.g. Microsoft's CRT and WebView2 loader: never
# re-signed) and 'Broken' (a signature that doesn't verify: tampered or corrupt, fails the build).
function Get-SigningPlan {
    param([Parameter(Mandatory)][string]$Dir)
    $plan = [ordered]@{ Sign = @(); Keep = @(); Broken = @(); Status = @{} }
    foreach ($file in Get-ChildItem -LiteralPath $Dir -Recurse -File) {
        if (-not (Test-PortableExecutable $file.FullName)) { continue }
        $sig = Get-AuthenticodeSignature -LiteralPath $file.FullName
        $plan.Status[$file.FullName] = [string]$sig.Status
        switch ($sig.Status) {
            'NotSigned' { $plan.Sign += $file.FullName }
            'Valid' { $plan.Keep += $file.FullName }
            default { $plan.Broken += $file.FullName }
        }
    }
    return [pscustomobject]$plan
}

# Checks one file we signed: valid, timestamped, signed by ExpectedSubject (when given).
# AllowUntrustedRoot exists only for tools\signing-selftest.ps1 (a throwaway self-signed
# certificate is never added to a trusted store); package.ps1 never passes it.
function Test-OurSignature {
    param([Parameter(Mandatory)][string]$Path, [string]$ExpectedSubject = '', [switch]$AllowUntrustedRoot)
    $sig = Get-AuthenticodeSignature -LiteralPath $Path
    $bStatusOk = $sig.Status -eq 'Valid'
    if (-not $bStatusOk -and $AllowUntrustedRoot -and $sig.Status -eq 'UnknownError' -and $sig.SignerCertificate) {
        # Accept only "chain ends in an untrusted root": the hash and signature themselves verify.
        $chain = New-Object Security.Cryptography.X509Certificates.X509Chain
        $chain.ChainPolicy.RevocationMode = 'NoCheck'
        [void]$chain.Build($sig.SignerCertificate)
        $flags = $chain.ChainStatus | ForEach-Object { $_.Status }
        $bStatusOk = @($flags | Where-Object { $_ -ne 'UntrustedRoot' -and $_ -ne 'NoError' }).Count -eq 0
    }
    if (-not $bStatusOk) { return "$Path : signature $($sig.Status)" }
    if (-not $sig.TimeStamperCertificate) { return "$Path : not timestamped" }
    if ($ExpectedSubject -and $sig.SignerCertificate.Subject -ne $ExpectedSubject) { return "$Path : signed by '$($sig.SignerCertificate.Subject)', expected '$ExpectedSubject'" }
    return ''
}

# Problems with files we signed (empty when all are fine): each must pass Test-OurSignature
# against ExpectedSubject, then 'signtool verify /pa /all' (skipped for the self-test's
# untrusted throwaway root, which signtool rightly refuses).
function Get-SignedFileProblems {
    param([Parameter(Mandatory)][string[]]$Files, [string]$ExpectedSubject = '', [switch]$AllowUntrustedRoot)
    $problems = @()
    foreach ($f in $Files) {
        $why = Test-OurSignature -Path $f -ExpectedSubject $ExpectedSubject -AllowUntrustedRoot:$AllowUntrustedRoot
        if ($why) { $problems += $why }
    }
    if ($AllowUntrustedRoot -or $problems) { return $problems }
    $ErrorActionPreference = 'Continue' # signtool writes to stderr; its exit code decides
    $tool = Find-SignTool
    for ($i = 0; $i -lt $Files.Count; $i += 32) {
        $batch = @($Files[$i..([Math]::Min($i + 31, $Files.Count - 1))])
        $output = & $tool verify /pa /all /q @batch 2>&1
        if ($LASTEXITCODE -ne 0) { $problems += "signtool verify failed:`n$($output -join "`n")" }
    }
    return $problems
}

# Signs every unsigned PE under Dir, then verifies that EVERY PE under Dir is validly signed
# (ours timestamped and by one subject). Throws on any problem. DryRun only prints the plan.
function Invoke-DistSigning {
    param([Parameter(Mandatory)]$Config, [Parameter(Mandatory)][string]$Dir, [switch]$DryRun, [switch]$AllowUntrustedRoot)
    $plan = Get-SigningPlan -Dir $Dir
    if ($plan.Broken) { throw "files with a broken signature (not re-signed):`n  $(($plan.Broken | ForEach-Object { "$_ ($($plan.Status[$_]))" }) -join "`n  ")" }
    Write-Host "signing plan: $($plan.Sign.Count) to sign, $($plan.Keep.Count) already signed (kept)"
    if ($DryRun) {
        $plan.Sign | ForEach-Object { Write-Host "  sign  $_" }
        $plan.Keep | ForEach-Object { Write-Host "  keep  $_" }
        return $plan
    }
    if ($plan.Sign) {
        $tool = Find-SignTool
        Invoke-SignFiles -Config $Config -SignTool $tool -Files $plan.Sign
    }
    Assert-DistSigned -Dir $Dir -Signed $plan.Sign -AllowUntrustedRoot:$AllowUntrustedRoot
    return $plan
}

# The verify step: every PE under Dir must be signed and valid; the files in Signed must be
# timestamped, carry one and the same subject, and pass 'signtool verify /pa /all'.
function Assert-DistSigned {
    param([Parameter(Mandatory)][string]$Dir, [string[]]$Signed = @(), [switch]$AllowUntrustedRoot)
    $problems = @()
    $after = Get-SigningPlan -Dir $Dir
    foreach ($f in $after.Sign) { $problems += "$f : not signed" }
    foreach ($f in $after.Broken) {
        # A self-test file signed with the throwaway certificate is checked by Test-OurSignature below.
        if ($AllowUntrustedRoot -and $Signed -contains $f) { continue }
        $problems += "$f : signature $($after.Status[$f])"
    }
    $subject = ''
    if ($Signed -and -not $problems) {
        $subject = (Get-AuthenticodeSignature -LiteralPath $Signed[0]).SignerCertificate.Subject
        $problems += @(Get-SignedFileProblems -Files $Signed -ExpectedSubject $subject -AllowUntrustedRoot:$AllowUntrustedRoot)
    }
    if ($problems) { throw "signature check failed:`n  $($problems -join "`n  ")" }
    $what = if ($subject) { "; ours by $subject" } else { '' }
    Write-Host "signature check passed: every PE file under $Dir is signed$what"
}
