# Inno Setup's SignTool for Unrecorded.iss (M9-47, ADR-0144): signs one file (the uninstaller
# while ISCC compiles, then the finished setup.exe) with the configuration tools\package.ps1 put
# in the environment (tools\signing.ps1), then checks the signature. Exit code 0 only if the file
# ends up validly signed and timestamped; ISCC fails the build otherwise. Not meant to be run by hand.
param([Parameter(Mandatory)][string]$File)

$ErrorActionPreference = 'Stop'
try {
    . (Join-Path $PSScriptRoot 'signing.ps1')
    $config = Get-SigningConfig
    if ($config.Mode -eq 'none') { throw 'UNRECORDED_SIGN_MODE is not set: package.ps1 enables SignTool only when signing is on' }
    $tool = Find-SignTool
    Invoke-SignFiles -Config $config -SignTool $tool -Files @($File)
    $why = Test-OurSignature -Path $File -AllowUntrustedRoot:($env:UNRECORDED_SIGN_SELFTEST -eq '1')
    if ($why) { throw $why }
    exit 0
} catch {
    [Console]::Error.WriteLine("sign-file.ps1: $($_.Exception.Message)")
    exit 1
}
