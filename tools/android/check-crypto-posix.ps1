# Runs the shared crypto known-answer suite (tests/engine/Crypto/CryptoVectors.cpp) against the
# engine's POSIX crypto backend: Platform/Posix/Hash.cpp, AesGcm.cpp and SecureMemory.cpp on
# OpenSSL libcrypto (14.1.2, ADR-0257). The Windows test run covers the CNG backend; this covers
# the other one before an emulator exists (14.1.9 runs it on Android itself).
#
# Why a Linux container: building OpenSSL for Windows needs three more build tools through the
# dependency gate (Strawberry Perl, NASM, jom; docs/DEPENDENCIES.md "Audit 2026-12-30: utf8proc
# and the crypto vectors"). The POSIX files are plain POSIX, so they are run where they are
# native: the Jam server's pinned Alpine base image (already audited), with OpenSSL 3.5.10 built
# from the same release tarball as the Android overlay (SHA-512 checked against
# ports/openssl/portfile.cmake) and the same Configure options as the Android build.
#
#   powershell -File tools\android\check-crypto-posix.ps1
#
# Needs Docker. The container sees the repo read-only and the tarball's folder read-only; it
# downloads Alpine's compiler packages (signed APK index) and nothing else.
param(
    # openssl-3.5.10.tar.gz; defaults to vcpkg's download cache, else it is downloaded.
    [string]$Tarball = ""
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)

$portfile = Get-Content (Join-Path $repo 'ports/openssl/portfile.cmake') -Raw
$version = (Get-Content (Join-Path $repo 'ports/openssl/vcpkg.json') -Raw | ConvertFrom-Json).version
if ($portfile -notmatch 'SHA512 ([0-9a-f]{128})') { throw "no SHA512 pin in ports/openssl/portfile.cmake" }
$pin = $Matches[1]
$name = "openssl-$version.tar.gz"
if (-not $Tarball -and $env:VCPKG_ROOT) {
    $cached = Join-Path $env:VCPKG_ROOT "downloads/$name"
    if (Test-Path $cached) { $Tarball = $cached }
}
if (-not $Tarball) {
    $dir = Join-Path ([IO.Path]::GetTempPath()) "ytm-openssl-$version"
    New-Item -ItemType Directory -Force $dir | Out-Null
    $Tarball = Join-Path $dir $name
    if (-not (Test-Path $Tarball)) {
        Invoke-WebRequest "https://github.com/openssl/openssl/releases/download/openssl-$version/$name" -OutFile $Tarball -UseBasicParsing
    }
}
$actual = (Get-FileHash $Tarball -Algorithm SHA512).Hash.ToLowerInvariant()
if ($actual -ne $pin) { throw "$Tarball SHA-512 $actual does not match the overlay's pin $pin" }

$dockerfile = Get-Content (Join-Path $repo 'server/jam/Dockerfile') -Raw
if ($dockerfile -notmatch 'ARG NODE_IMAGE=(\S+@sha256:[0-9a-f]{64})') { throw "no pinned NODE_IMAGE in server/jam/Dockerfile" }
$image = $Matches[1]

# The POSIX crypto files, their portable half and the runner.
$sources = @(
    'engine/Private/Crypto/Hash.cpp',
    'engine/Private/Platform/Posix/Hash.cpp',
    'engine/Private/Platform/Posix/AesGcm.cpp',
    'engine/Private/Platform/Posix/SecureMemory.cpp',
    'engine/Private/Core/Result.cpp',
    'tests/engine/Crypto/CryptoVectors.cpp',
    'tests/engine/Crypto/CryptoVectorsMain.cpp') -join ' '
# Android's Configure options (ports/openssl/portfile.cmake) plus no-apps and no-autoload-config
# (the Android triplet's OPENSSL_NO_AUTOLOAD_CONFIG).
$configure = 'no-shared no-tests no-docs no-dtls no-rfc3779 no-srp no-ssl3 no-comp no-engine no-dynamic-engine no-legacy no-apps no-autoload-config'
$script = @"
set -e
apk add --no-cache --quiet build-base perl linux-headers
cd /tmp && tar xzf /dist/$name && cd openssl-$version
./Configure $configure --prefix=/opt/ossl --libdir=lib > /tmp/configure.log
make -j`$(nproc) build_libs > /tmp/make.log 2>&1 || { tail -40 /tmp/make.log; exit 1; }
cd /src
g++ -std=c++23 -O1 -Wall -Wextra -Wshadow -Wconversion -Wno-sign-conversion -Werror -I/src -isystem /tmp/openssl-$version/include \
    $sources /tmp/openssl-$version/libcrypto.a -o /tmp/crypto-vectors
/tmp/crypto-vectors
"@ -replace "`r", ''
$tarDir = (Split-Path -Parent (Resolve-Path $Tarball)).Replace('\', '/')
$src = $repo.Replace('\', '/')
docker run --rm -v "${src}:/src:ro" -v "${tarDir}:/dist:ro" $image sh -c $script
if ($LASTEXITCODE -ne 0) { throw "the POSIX crypto vectors failed (exit $LASTEXITCODE)" }
Write-Host "POSIX crypto backend (OpenSSL $version libcrypto) passes the shared known-answer suite"
