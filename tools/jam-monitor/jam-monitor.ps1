<#
.SYNOPSIS
    Watches the Unrecorded Jam production servers from this PC and shows a Windows toast when a
    server goes down, comes back, or its certificate is about to expire (JAM_OPERATIONS.md,
    "Monitoring and alerts"; ADR-0187).

.DESCRIPTION
    Each check opens a TLS connection to every server on 443 with normal certificate validation
    (chain, the IP as the name, dates), sends GET /meta over it and expects the Jam service's JSON.
    The served certificate's expiry is read from the same connection. A toast is shown only when a
    server's state changes; the last states live in local/jam-monitor/state.json (gitignored).

    A server counts as down after two failed checks in a row (about 10 minutes when scheduled), so
    a single dropped packet doesn't toast. When Windows reports no internet connection, the check
    is skipped and no state changes.

    Windows PowerShell 5.1, no modules: toasts go through the built-in WinRT
    Windows.UI.Notifications API under PowerShell's own app id.

.PARAMETER Once
    Run one check now and print the result (toasts on state changes, like the scheduled run).
.PARAMETER Install
    Register the per-user scheduled task "Unrecorded Jam monitor": every 5 minutes while you are
    logged on, hidden window, no admin rights.
.PARAMETER Uninstall
    Remove the scheduled task (state and log stay in local/jam-monitor/).
.PARAMETER TestToast
    Show one sample toast to check that notifications reach the desktop.
#>
[CmdletBinding(DefaultParameterSetName = 'Run')]
param(
    [Parameter(ParameterSetName = 'Once')][switch]$Once,
    [Parameter(ParameterSetName = 'Install')][switch]$Install,
    [Parameter(ParameterSetName = 'Uninstall')][switch]$Uninstall,
    [Parameter(ParameterSetName = 'TestToast')][switch]$TestToast
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

# ---- Configuration -------------------------------------------------------------------------

<# The servers built into the app (engine/*/Jam/JamServers.*). #>
$Servers = @(
    @{ Id = 'eu-1'; Name = 'Europe'; Host = '52.19.60.1' },
    @{ Id = 'us-1'; Name = 'United States'; Host = '34.224.92.182' }
)
<# Same threshold as the CloudWatch cert-expiring alarm: Caddy renews 160-hour certificates with 2.2+ days left. #>
$CertWarnDays = 2.0
<# Consecutive failures before a server counts as down. #>
$FailuresForDown = 2
<# Connect, handshake and read budget per server, in milliseconds. #>
$TimeoutMs = 10000
$TaskName = 'Unrecorded Jam monitor'
<# PowerShell's registered AppUserModelID, so toasts show without registering our own. #>
$ToastAppId = '{1AC14E77-02E7-4E5D-B744-2EB1AE5198B7}\WindowsPowerShell\v1.0\powershell.exe'

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$StateDir = Join-Path $RepoRoot 'local\jam-monitor'
$StatePath = Join-Path $StateDir 'state.json'
$LogPath = Join-Path $StateDir 'monitor.log'

# ---- Helpers -------------------------------------------------------------------------------

<# Appends one line to the log, keeping it under ~256 KB. #>
function Write-MonitorLog([string]$Message) {
    if (-not (Test-Path $StateDir)) { New-Item -ItemType Directory -Force -Path $StateDir | Out-Null }
    if ((Test-Path $LogPath) -and (Get-Item $LogPath).Length -gt 256KB) {
        $Keep = Get-Content $LogPath -Tail 500
        Set-Content -Path $LogPath -Value $Keep -Encoding UTF8
    }
    $Line = '{0:yyyy-MM-dd HH:mm:ss} {1}' -f (Get-Date), $Message
    Add-Content -Path $LogPath -Value $Line -Encoding UTF8
}

<# Shows a toast with a title and one line of text. #>
function Show-Toast([string]$Title, [string]$Text) {
    [void][Windows.UI.Notifications.ToastNotificationManager, Windows.UI.Notifications, ContentType = WindowsRuntime]
    [void][Windows.Data.Xml.Dom.XmlDocument, Windows.Data.Xml.Dom.XmlDocument, ContentType = WindowsRuntime]
    $Escape = { param($S) [System.Security.SecurityElement]::Escape($S) }
    $Xml = New-Object Windows.Data.Xml.Dom.XmlDocument
    $Xml.LoadXml(("<toast><visual><binding template=""ToastGeneric""><text>{0}</text><text>{1}</text></binding></visual></toast>" -f (& $Escape $Title), (& $Escape $Text)))
    $Toast = New-Object Windows.UI.Notifications.ToastNotification $Xml
    $Toast.Tag = 'jam-' + [Guid]::NewGuid().ToString('N').Substring(0, 8)
    $Toast.Group = 'unrecorded-jam'
    [Windows.UI.Notifications.ToastNotificationManager]::CreateToastNotifier($ToastAppId).Show($Toast)
}

<# True when Windows' network list manager says this PC can reach the internet. #>
function Test-Internet {
    try {
        $Nlm = [Activator]::CreateInstance([Type]::GetTypeFromCLSID([Guid]'DCB00C01-570F-4A9B-8D69-199FDBA5723B'))
        return [bool]$Nlm.IsConnectedToInternet
    } catch {
        return $true
    }
}

<#
  Checks one server: TLS with normal validation (the IP as the name), GET /meta on the same
  connection. Returns Up, CertValid, CertDaysLeft and Error.
#>
function Test-JamServer([hashtable]$Server) {
    $Result = [ordered]@{ Up = $false; CertValid = $false; CertDaysLeft = $null; Error = '' }
    $Client = New-Object System.Net.Sockets.TcpClient
    try {
        $Connect = $Client.BeginConnect($Server.Host, 443, $null, $null)
        if (-not $Connect.AsyncWaitHandle.WaitOne($TimeoutMs)) { throw "connect timed out" }
        $Client.EndConnect($Connect)
        $Client.ReceiveTimeout = $TimeoutMs
        $Client.SendTimeout = $TimeoutMs

        # Record the policy errors instead of failing the handshake, so an invalid certificate is
        # reported as such while /meta is still asked (up but invalid is a distinct state).
        $script:PolicyErrors = $null
        $Callback = [System.Net.Security.RemoteCertificateValidationCallback] {
            param($Sender, $Cert, $Chain, $Errors)
            $script:PolicyErrors = $Errors
            return $true
        }
        $Ssl = New-Object System.Net.Security.SslStream($Client.GetStream(), $false, $Callback)
        $Protocols = [System.Security.Authentication.SslProtocols]::Tls12
        try { $Protocols = $Protocols -bor [System.Security.Authentication.SslProtocols]'Tls13' } catch { }
        try {
            $Ssl.AuthenticateAsClient($Server.Host, $null, $Protocols, $true)
        } catch {
            $Ssl.AuthenticateAsClient($Server.Host, $null, [System.Security.Authentication.SslProtocols]::Tls12, $true)
        }

        $Cert = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2 $Ssl.RemoteCertificate
        $Result.CertDaysLeft = [Math]::Round(($Cert.NotAfter.ToUniversalTime() - [DateTime]::UtcNow).TotalDays, 2)
        $Result.CertValid = ($script:PolicyErrors -eq [System.Net.Security.SslPolicyErrors]::None)
        if (-not $Result.CertValid) { $Result.Error = "certificate: $script:PolicyErrors" }

        $Request = "GET /meta HTTP/1.1`r`nHost: $($Server.Host)`r`nUser-Agent: unrecorded-jam-monitor`r`nAccept: application/json`r`nConnection: close`r`n`r`n"
        $Bytes = [System.Text.Encoding]::ASCII.GetBytes($Request)
        $Ssl.Write($Bytes, 0, $Bytes.Length)
        $Ssl.Flush()
        $Reader = New-Object System.IO.StreamReader($Ssl, [System.Text.Encoding]::UTF8)
        $Response = $Reader.ReadToEnd()
        if ($Response -match '^HTTP/1\.[01] 200' -and $Response -match '"service"\s*:\s*"unrecorded-jam"') {
            $Result.Up = $true
        } elseif (-not $Result.Error) {
            $Result.Error = 'meta: ' + (($Response -split "`r`n")[0])
        }
    } catch {
        $Result.Error = $_.Exception.GetBaseException().Message
    } finally {
        $Client.Close()
    }
    return $Result
}

<# Reads the saved states (server id -> status, failures, last cert days). #>
function Read-State {
    if (-not (Test-Path $StatePath)) { return @{} }
    try {
        $Json = Get-Content $StatePath -Raw | ConvertFrom-Json
        $State = @{}
        foreach ($P in $Json.PSObject.Properties) {
            $State[$P.Name] = @{ Status = $P.Value.Status; Failures = [int]$P.Value.Failures; CertDaysLeft = $P.Value.CertDaysLeft; Checked = $P.Value.Checked }
        }
        return $State
    } catch {
        return @{}
    }
}

<# Writes the states back. #>
function Write-State([hashtable]$State) {
    if (-not (Test-Path $StateDir)) { New-Item -ItemType Directory -Force -Path $StateDir | Out-Null }
    $State | ConvertTo-Json -Depth 4 | Set-Content -Path $StatePath -Encoding UTF8
}

<#
  One round: checks every server, works out each one's status (up, down, cert-invalid,
  cert-expiring) and toasts the changes. Returns the per-server results.
#>
function Invoke-Check([switch]$Show) {
    if (-not (Test-Internet)) {
        Write-MonitorLog 'skipped: Windows reports no internet connection'
        if ($Show) { Write-Host 'No internet connection according to Windows; skipped.' }
        return
    }
    $State = Read-State
    foreach ($Server in $Servers) {
        $R = Test-JamServer $Server
        $Prev = $State[$Server.Id]
        if ($null -eq $Prev) { $Prev = @{ Status = 'unknown'; Failures = 0; CertDaysLeft = $null; Checked = $null } }

        $Failures = if ($R.Up) { 0 } else { $Prev.Failures + 1 }
        if (-not $R.Up -and $Failures -lt $FailuresForDown -and $Prev.Status -ne 'unknown') {
            $Status = $Prev.Status       # one failure: keep the previous state, check again next round
        } elseif (-not $R.Up) {
            $Status = 'down'
        } elseif (-not $R.CertValid) {
            $Status = 'cert-invalid'
        } elseif ($R.CertDaysLeft -lt $CertWarnDays) {
            $Status = 'cert-expiring'
        } else {
            $Status = 'up'
        }

        $Line = '{0} ({1}): {2}; up={3} cert_valid={4} cert_days_left={5} failures={6} {7}' -f $Server.Id, $Server.Host, $Status, $R.Up, $R.CertValid, $R.CertDaysLeft, $Failures, $R.Error
        Write-MonitorLog $Line
        if ($Show) { Write-Host $Line }

        # The first run only records the state, unless something is already wrong.
        $Changed = ($Status -ne $Prev.Status) -and -not ($Prev.Status -eq 'unknown' -and $Status -eq 'up')
        if ($Changed) {
            $Title = "Jam $($Server.Name) ($($Server.Id))"
            switch ($Status) {
                'down'          { $Text = "Server down: https://$($Server.Host)/meta failed twice in a row ($($R.Error))." }
                'cert-invalid'  { $Text = "Certificate not valid ($($R.Error)). Clients can't connect." }
                'cert-expiring' { $Text = "Certificate expires in $($R.CertDaysLeft) days: Caddy's renewal is overdue." }
                'up'            { $Text = "Back to normal (certificate: $($R.CertDaysLeft) days left)." }
            }
            try { Show-Toast $Title $Text } catch { Write-MonitorLog "toast failed: $($_.Exception.Message)" }
            Write-MonitorLog "toast: $Title - $Text"
        }
        $State[$Server.Id] = @{ Status = $Status; Failures = $Failures; CertDaysLeft = $R.CertDaysLeft; Checked = (Get-Date).ToString('o') }
    }
    Write-State $State
}

# ---- Entry points --------------------------------------------------------------------------

if ($Install) {
    $Script = $PSCommandPath
    # conhost --headless runs the console host without a window (no flash every 5 minutes).
    $TaskArgs = "--headless powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -WindowStyle Hidden -File `"$Script`""
    $Action = New-ScheduledTaskAction -Execute "$env:SystemRoot\System32\conhost.exe" -Argument $TaskArgs -WorkingDirectory $RepoRoot
    $Repeat = New-ScheduledTaskTrigger -Once -At (Get-Date).AddMinutes(1) -RepetitionInterval (New-TimeSpan -Minutes 5)
    $Logon = New-ScheduledTaskTrigger -AtLogOn -User "$env:USERDOMAIN\$env:USERNAME"
    $Principal = New-ScheduledTaskPrincipal -UserId "$env:USERDOMAIN\$env:USERNAME" -LogonType Interactive -RunLevel Limited
    $Settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -StartWhenAvailable `
        -ExecutionTimeLimit (New-TimeSpan -Minutes 2) -MultipleInstances IgnoreNew -Hidden
    Register-ScheduledTask -TaskName $TaskName -Action $Action -Trigger @($Repeat, $Logon) -Principal $Principal `
        -Settings $Settings -Description 'Checks the Unrecorded Jam servers every 5 minutes and shows a toast when one goes down, comes back, or its certificate is expiring (tools/jam-monitor).' -Force | Out-Null
    Write-Host "Registered scheduled task '$TaskName' (every 5 minutes while you are logged on)."
    Write-Host "State and log: $StateDir"
    return
}

if ($Uninstall) {
    if (Get-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue) {
        Unregister-ScheduledTask -TaskName $TaskName -Confirm:$false
        Write-Host "Removed scheduled task '$TaskName'."
    } else {
        Write-Host "No scheduled task '$TaskName'."
    }
    return
}

if ($TestToast) {
    Show-Toast 'Jam monitor test' 'Notifications from the Unrecorded Jam monitor reach this desktop.'
    Write-Host 'Test toast shown.'
    return
}

Invoke-Check -Show:$Once
