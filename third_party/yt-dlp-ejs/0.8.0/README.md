# yt-dlp-ejs 0.8.0 (vendored)

JavaScript challenge solver (YouTube signature + n-parameter) by the yt-dlp project.
Runs **only** inside `ytm-jsbox` (a capability-less AppContainer, job-confined, no host APIs), see ADR-0010b and ADR-0016.

| | |
|---|---|
| Source | https://github.com/yt-dlp/ejs (Unlicense; bundles meriyah ISC + astring MIT) |
| Obtained from | PyPI wheel `yt_dlp_ejs-0.8.0-py3-none-any.whl` |
| Wheel SHA-256 | `79300e5fca7f937a1eeede11f0456862c1b41107ce1d726871e0207424f4bdb4` (matches PyPI) |
| Provenance | PyPI attestation: published by GitHub Actions, repo `yt-dlp/ejs`, workflow `release.yml` |
| core.min.js SHA-256 | `18da6ce0758b416e7ae645084f4f8801f9f9d59d6c477c05eaa0ff94ebd8cc00` |
| lib.min.js SHA-256 | `c55987fe697e5b9ee18830163f7af85327e9bb5c3e674b969d38c8d205eaa577` |
| Review (2026-11-26) | core.min.js read in full: AST-locates the URL-building function, wraps it for sig/n, installs empty env stubs; no network/host access. lib.min.js scanned: no host APIs (`import(` hits are parser syntax handling). |

The engine verifies both SHA-256 values before loading (`CipherSolver`). Update = new folder + new hashes + new review.
