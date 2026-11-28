# Renders the repository's LICENSE (Markdown) as plain text for the installer's licence page and the
# app folder: Inno Setup shows the file verbatim, so Markdown marks (#, **, [links](#...)) would show.
# Generated at packaging time from LICENSE, so the two can never drift.
#
#   powershell -File tools\installer\license-to-text.ps1 -Source LICENSE -Destination out\LICENSE.txt
param(
    [Parameter(Mandatory)][string]$Source,
    [Parameter(Mandatory)][string]$Destination
)
$ErrorActionPreference = 'Stop'

$out = New-Object System.Collections.Generic.List[string]
foreach ($raw in [IO.File]::ReadAllLines((Resolve-Path $Source))) {
    $line = $raw
    # Inline marks: links keep their text, autolinks their URL, emphasis and code lose the markers.
    $line = [regex]::Replace($line, '\[([^\]]+)\]\([^)]*\)', '$1')
    $line = [regex]::Replace($line, '<(https?://[^>]+)>', '$1')
    $line = [regex]::Replace($line, '\*\*\*(.+?)\*\*\*', '$1')
    $line = [regex]::Replace($line, '\*\*(.+?)\*\*', '$1')
    $line = [regex]::Replace($line, '(?<![\w*])\*(?!\s)(.+?)(?<!\s)\*(?![\w*])', '$1')
    $line = [regex]::Replace($line, '`([^`]+)`', '$1')
    $line = $line -replace '  +', ' '

    if ($line -match '^#\s+(.+)$') {
        # The title: underlined with '='.
        $title = $Matches[1].Trim()
        $out.Add($title)
        $out.Add('=' * $title.Length)
        continue
    }
    if ($line -match '^#{2,}\s+(.+)$') {
        # Section headings: underlined with '-'.
        $heading = $Matches[1].Trim()
        $out.Add($heading)
        $out.Add('-' * $heading.Length)
        continue
    }
    if ($line -match '^>\s?(.*)$') {
        $out.Add('    ' + $Matches[1])
        continue
    }
    $out.Add($line.TrimEnd())
}

# Collapse runs of blank lines (the Markdown spacing) to one.
$text = (($out -join "`r`n") -replace "(\r\n){3,}", "`r`n`r`n").Trim() + "`r`n"
$dir = Split-Path -Parent $Destination
if ($dir -and -not (Test-Path $dir)) { New-Item -ItemType Directory -Force $dir | Out-Null }
# UTF-8 with BOM: Inno Setup reads a BOM-marked file as UTF-8 (the copyright line has no ASCII-only guarantee).
[IO.File]::WriteAllText($Destination, $text, (New-Object Text.UTF8Encoding $true))
