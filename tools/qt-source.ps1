# Shared by tools/build-qt.ps1 (desktop) and tools/build-qt-android.ps1 (Android): downloads a Qt
# submodule source tarball and refuses it unless its SHA-256 matches the value pinned in
# tools/qt-<version>.sha256 AND the .sha256 file download.qt.io serves. Both builds therefore
# compile the same verified sources. Dot-source it, then call Get-VerifiedQtSource.

function Get-PinnedQtHashes([string]$Version) {
    # Hashes pinned in the repo (tools/qt-<version>.sha256). The server's .sha256 must agree
    # with them, so a compromised server or mirror can't swap in different sources unnoticed.
    $pinFile = Join-Path $PSScriptRoot "qt-$Version.sha256"
    if (-not (Test-Path $pinFile)) { throw "No pinned hashes at $pinFile. Record and review them before building a new Qt version." }
    $pinned = @{}
    Get-Content $pinFile | Where-Object { $_ -match '^([0-9a-f]{64})\s+(\S+)$' } | ForEach-Object { $pinned[$matches[2]] = $matches[1] }
    return $pinned
}

function Get-VerifiedQtSource([string]$Module, [string]$Version, [string]$SrcRoot, [hashtable]$Pinned) {
    $majorMinor = ($Version -split '\.')[0..1] -join '.'
    $baseUrl  = "https://download.qt.io/official_releases/qt/$majorMinor/$Version/submodules"
    $file     = "$Module-everywhere-src-$Version.tar.xz"
    $archive  = Join-Path $SrcRoot $file
    $expected = $Pinned[$file]
    if (-not $expected) { throw "No pinned SHA-256 for $file in tools/qt-$Version.sha256" }
    $served = ((Invoke-WebRequest "$baseUrl/$file.sha256" -UseBasicParsing).Content | Out-String).Trim().Split(' ')[0].ToLower()
    if ($served -ne $expected) { throw "Server checksum for $file ($served) differs from the pinned value ($expected). Aborting." }

    if (-not (Test-Path $archive) -or (Get-FileHash $archive -Algorithm SHA256).Hash.ToLower() -ne $expected) {
        Write-Host "Downloading $file"
        Invoke-WebRequest "$baseUrl/$file" -OutFile $archive -UseBasicParsing
    }
    $actual = (Get-FileHash $archive -Algorithm SHA256).Hash.ToLower()
    if ($actual -ne $expected) { Remove-Item $archive; throw "SHA-256 MISMATCH for $file (expected $expected, got $actual). Aborting." }
    Write-Host "Verified $file  sha256=$actual"

    $dir = Join-Path $SrcRoot "$Module-everywhere-src-$Version"
    if (-not (Test-Path $dir)) { tar -xf $archive -C $SrcRoot; if ($LASTEXITCODE) { throw "extract failed: $file" } }
    return $dir
}
