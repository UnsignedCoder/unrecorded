# Stream resolver

> **When to read this:** touching `/player`, the cipher or n-param transform, PoToken, format selection, URL expiry, or when playback breaks after a YouTube change (start in `TROUBLESHOOTING.md`).

**Status:** Planned (Phase 3). Highest-risk phase, so it opens with a time-boxed spike.

## Resolve flow

```mermaid
flowchart TD
    A["Resolve videoId"] --> P["POST /player<br/>signatureTimestamp, client strategy chain"]
    P --> PS{"playabilityStatus"}
    PS -- "UNPLAYABLE / LOGIN_REQUIRED / AGE_CHECK" --> ERR["typed error<br/>UI shows reason"]
    PS -- OK --> SD{"adaptiveFormats<br/>offered?"}
    SD -- "SABR only" --> NF["NeedsFallback"]
    SD -- yes --> JS["PlayerJsCache<br/>base.js per player id"]
    JS --> QJ["JsRuntime QuickJS<br/>memory + time limits"]
    QJ --> SIG["decipher signature"]
    QJ --> N["transform n-param"]
    PT["PoToken<br/>feature-flagged"] -.-> URL
    SIG --> URL["playable URL"]
    N --> URL
    URL --> FS["FormatSelector<br/>quality + codec"]
    FS --> OUT["URL + expire + loudnessDb<br/>+ playbackTracking"]
```

## URL lifecycle

```mermaid
stateDiagram-v2
    [*] --> Resolved
    Resolved --> Fetching: ranged GET, max 10MB per range
    Fetching --> Fetching: next range
    Fetching --> ReResolving: HTTP 403
    Resolved --> ReResolving: expire approaching
    ReResolving --> Fetching: resume at byte offset
    ReResolving --> Fallback: resolve fails or SABR only
    Fetching --> [*]: track complete
```

## Design decisions

- **Client strategy chain:** `WEB_REMIX` with cookies first, then ordered alternates. The spike (3.0) decides the order.
- **QuickJS-ng runs only YouTube's snippets** (signature decipher, n-param, BotGuard). It has memory and time limits. Function sources are extracted with a multi-pattern regex list (yt-dlp style) and cached per player version.
- **PoToken:** BotGuard challenge run in QuickJS with a minimal DOM shim (bgutils approach). GVS PoToken bound to `visitorData`/`dataSyncId`, cached with a TTL. Behind a feature flag, on only if the spike shows it's needed.
- **Formats:** Auto (Premium 256k), High, Normal, Low, plus a codec preference (Opus or AAC). Audio-only formats preferred. Premium itags: **774** (Opus ~256k) and **141** (AAC 256k).
- **Ranged chunks ≤10MB** (`&range=`) to avoid throttling. On 403, re-resolve and resume from the byte offset. Re-resolve proactively before `expire`.
- **SABR-only** responses return `NeedsFallback` and the `FallbackBackend` takes over.
- **Health canary:** startup self-test on a known track plus `ytm-cli resolve <id>`. On failure: switch to fallback, show a non-blocking banner, log under `LogStream`.

## Tasks (from the plan)

- [ ] 3.0 Spike: which client contexts return `adaptiveFormats`, is PoToken required, is SABR enforced, are itags 774/141 reachable. Record results here and in `DECISIONS.md`.
- [ ] 3.1 `/player` request, `playabilityStatus`, `adaptiveFormats`, `audioConfig.loudnessDb`, `playbackTracking`
- [ ] 3.2 base.js cache, QuickJS runtime, cipher + n-param extraction, tests on stored base.js fixtures
- [ ] 3.3 PoToken (flagged)
- [ ] 3.4 FormatSelector
- [ ] 3.5 URL lifecycle: `expire`, proactive re-resolve, ≤10MB ranges, 403 resume
- [ ] 3.6 SABR detection → `NeedsFallback`
- [ ] 3.7 Health canary and banner

**Exit M3:** 50 varied tracks resolve (Premium quality where available), region-locked tracks report UNPLAYABLE cleanly, the fallback plays a track.

## Spike results

| Question | Answer | Date |
|---|---|---|
| Client contexts returning `adaptiveFormats` | | |
| PoToken required? | | |
| SABR enforced? | | |
| itag 774 / 141 reachable? | | |

## Breakage playbook

1. Run `ytm-cli resolve <known id>` and read `LogStream` at Debug.
2. Decide which stage failed: `/player` status, base.js regex match, QuickJS execution, PoToken, or 403 on fetch.
3. Regex miss: grab the new base.js into `local/`, add a pattern to the list, add a fixture with a known input/output pair.
4. Confirm the fallback kicked in for users meanwhile.
5. Log the incident in `TROUBLESHOOTING.md` with the fix commit.

## Open questions / to fill in during implementation

- Order of the client strategy chain after the spike.
- QuickJS memory and time limits that are safe but sufficient.
- PoToken TTL and what invalidates it.
- How far ahead of `expire` to re-resolve.
- Canary track id (stable, globally available).

## Spike results: 2026-11-26 (3.0, signed out; Premium run pending sign-in)

Live `/player` with `WEB_REMIX` 1.20261124.13.00, player `b485e332`, signatureTimestamp **20779** (read from base.js, 2.7 MB):

| Finding | Detail | Consequence |
|---|---|---|
| Playability | `OK` for public music videos | Native path viable |
| Adaptive formats still offered | Yes, **alongside** `serverAbrStreamingUrl` (SABR), not SABR-only | 3.6 SABR detection stays as a guard, not the default path |
| Audio itags (signed out) | 140 (AAC 128k), 249/250/251 (Opus); **no 141** (256k, expected only for Premium sessions) | ADR-0014 holds: AAC 140/141 via Media Foundation |
| URL delivery | **100% `signatureCipher`**, no direct URLs | 3.2 cipher + n-param solver in the sandboxed QuickJS is **mandatory** for the native engine |
| `loudnessDb` | Present (e.g. -6.01) | Feeds `Player::SetTrackLoudnessDb` (4.6) |
| PoToken | Not yet determined | Next step: decipher one URL and test whether a ranged GET succeeds without a PoToken |

**Bug found by the spike:** signed-out requests intermittently looped through a consent redirect, because our hardened curl has no cookie engine. Fixed by sending `SOCS=CAI` (reject-all consent) on signed-out requests.

## Cipher / n-param solving (3.2, implemented 2026-11-26)

```mermaid
sequenceDiagram
    participant R as Resolver (engine)
    participant C as CipherSolver
    participant B as ytm-jsbox (low integrity, job)
    R->>C: PreparePlayer(playerId, base.js)
    C->>C: verify SHA-256 of lib.min.js + core.min.js
    C->>B: reset, load lib, alias meriyah/astring, load core, glue
    alt preprocessed player on disk
        C->>B: ytmAdopt(cached)
    else first time for this player
        C->>B: ytmPrepare(base.js) ~5.6 s, peak 176 MB
        B-->>C: preprocessed player (3.8 MB) -> disk cache
    end
    R->>C: Solve(sig[], n[])
    C->>B: ytmSolve(requests) ~0.3 s
    B-->>C: JSON (parsed as untrusted)
    C-->>R: Solutions{Sig, N}
```

- **Measured on player `b485e332`:** preprocessing takes 5.6 s, a solve takes 0.29 s, a warm restart from the disk cache takes 1.2 s, and the box peaks at 176 MB.
- **Limits:** see ADR-0015a.
- **Breakage:** if `Solve` returns "could not solve" after a player change, re-vendor a newer yt-dlp-ejs and update the hashes in `CipherSolver.h` (TROUBLESHOOTING).
- **Player id is a file name:** `CipherSolver::IsValidPlayerId` (1 to 32 of `[0-9A-Za-z_-]`) runs before *any* path is built from the id, in `PreparePlayer` (`<id>.pp.js`) and in `StreamResolver::EnsurePlayer` (`<id>.sts`, then the base.js download). A malformed id is `InvalidArgument`, which stops the client chain. Before the M6 pass, `EnsurePlayer` read `<id>.sts` first, so a poisoned context cache could point the read outside the cache folder (test `StreamResolver.RefusesTraversalPlayerIdBeforeTouchingDisk`).
- **Still to do in 3.2:**
  - 3.2.1: base.js download and cache wired into the resolver.
  - 3.2.5: an offline test against a stored base.js plus known pairs. A stored fixture has to stay out of git (2.7 MB, YouTube's code), so the offline test reads `local/fixtures/base_<id>.js` when it exists.

## StreamResolver (3.1, 3.2.1, 3.4, 3.5.1, 3.6; implemented 2026-11-26)

```mermaid
flowchart LR
    V[videoId] --> C{player id prepared?}
    C -- no --> J[download base.js once<br/>sts + CipherSolver.PreparePlayer]
    C -- yes --> P
    J --> P["/player (rate-limited)<br/>signatureTimestamp"]
    P --> M{playability}
    M -- not OK --> E[RegionRestricted / BotCheck /<br/>NotSignedIn / NotFound / Unplayable]
    M -- OK --> F{AAC format?<br/>141 > 140 > 139}
    F -- none, SABR offered --> FB[NeedsFallback]
    F -- yes --> S[one sandbox call:<br/>decipher s + transform n]
    S --> H{host is *.googlevideo.com?}
    H -- no --> X[reject]
    H -- yes --> R[ResolvedStream<br/>url, itag, clen, expire, loudnessDb]
```

**Live result (signed out, 2026-11-26):** two tracks resolved to itag 140, and a ranged GET of the first 64 KB returned HTTP 200 with an `ftyp` MP4 header. ~~No PoToken was needed.~~ **Corrected the same day, see below: signed out, only about the first minute is served.** The Premium run (itag 141, account-bound URLs) waits for sign-in.

Safety:
- The video id is validated (11 characters from `[A-Za-z0-9_-]`).
- base.js is fetched only from a same-origin `/s/player/` path.
- Resolved URLs must be on `*.googlevideo.com`.
- The solver output is parsed as untrusted JSON.

## Signed-out cut-off, client chain, URL lifecycle, canary (3.1.1, 3.5.2, 3.5.4, 3.7; 2026-11-26)

```mermaid
flowchart LR
    R[Resolve videoId] --> Q{signed in?}
    Q -- yes --> W1[WEB_REMIX + account]
    Q -- no --> W2[WEB_REMIX] -- no usable format --> A[ANDROID_VR<br/>no cookies, no player JS]
    W1 & W2 & A --> S[ResolvedStream]
    S --> O[OpenStream: RangeFetcher]
    O -- every chunk --> L{"expire - now < 5 min?"}
    L -- yes --> RR[re-resolve, same itag + length]
    L -- no --> G[ranged GET]
    G -- 403/410 --> RR
    RR --> G
```

**The cut-off (measured, ADR-0017).** Probing 64 KB windows of signed-out itag-140 URLs:

| Track | Size | Served | First 403 |
|---|---|---|---|
| `dQw4w9WgXcQ` (213 s) | 3.45 MB | 0 to 524 288 | 1 048 576 (≈65 s) |
| `kJQP7kiw5Fk` (282 s) | 4.56 MB | 0 to 1 048 576 | 1 310 720 (≈81 s) |

The same result came through `ANDROID_VR`, and with the client's User-Agent. Some resolves serve everything (the URLs carry a different `fexp`), so a test that passes once proves nothing: the canary checks every time. Premium needs no PoToken (public PO Token Guide), so this is confirmed or ruled out by the Premium run.

**URL lifecycle** (`StreamUrlLifecycle`, `OpenStream`):
- *Proactive (3.5.2):* before each range request, if the URL expires within the margin (5 min by default), re-resolve first. If that fails, the old URL is kept, and the 403 path is the second line of defence.
- *Reactive (3.5.4):* RangeFetcher's UrlRefresher forces a re-resolve on 403/410 and retries **the same byte range**, so the decoder never sees a gap. This is unit-tested with a fake server that rejects the old URL mid-file.
- A refresh is accepted only with the same itag and content length. Byte offsets into another encoding would decode garbage.

**Canary (3.7):** `RunStreamCanary` resolves `dQw4w9WgXcQ`, fetches the first 64 KB (it must be `ftyp`) and a 64 KB window at 75%. Any failure returns an error, and the caller switches to the fallback player and shows the banner. From the CLI, `ytm-cli canary` exits 0 on OK and 2 on FAIL. Measured warm: resolve 1.4 s, first bytes 0.15 s.

**CLI (3.7, 4.10):** `ytm-cli resolve <id> [auto|normal|low]` prints the itag, size, expiry, loudness and host (never the full URL). `ytm-cli play [--volume v] <id...>` streams natively; keys are space (pause), left/right (seek 10 s), n (next) and q (quit). The CLI ships `ytm-jsbox.exe` and `ejs/` next to itself, the same layout the installer uses. Measured cold-to-audio: **2.6 s** (LIVE test, null output).

## Solver regression fixtures (3.2.5)

```mermaid
flowchart LR
    R["ytm-cli record-player"] --> J["local/fixtures/base_id.js<br/>(gitignored, Google's code)"]
    R --> P["base_id.pairs.json<br/>3 sig + 3 n in -> out"]
    J & P --> T["CipherSolver.FIXTURE_*<br/>fresh prepare, re-solve, compare"]
```

First recording: player `b485e332`. Every sig and n output differs from its input (sig 104 -> 103 chars, n 16 -> 13), so the test really checks the transforms. Preprocessing takes 6.6 s.

## Premium run: 2026-11-26 (3.0.2, 3.3 decided)

```mermaid
flowchart LR
  signin[Signed in, Premium] --> player["/player via WEB_REMIX + cookies"]
  player --> formats["adaptiveFormats: 141 AAC 258k, 774 Opus 270k, 140, 249-251"]
  formats --> pick[FormatSelector picks 141: the engine decodes AAC]
  pick --> full[Full 3:33 track played natively, no PoToken]
```

| Question | Result |
|---|---|
| Premium itags reachable? | Yes: **141** (AAC, 258 kbps, AUDIO_QUALITY_HIGH) and **774** (Opus, 270 kbps). The engine picks 141 because it decodes AAC (ADR-0014); 774 needs an Opus decoder, which isn't worth a new dependency for 12 kbps. |
| SABR enforced? | No: plain `adaptiveFormats`, no SABR-only response. |
| PoToken needed? | No. The canary's 75% range and a full native playback (3:33 of 3:33, `ytm-cli play --native`) both succeeded without one. |
| Plays reported? | Stats pings sent without errors (4.9); see the M4 check in the roadmap for the history confirmation. |

**Decision (ADR-0035):** no PoToken minting. Signed-out users already get the fallback player, which plays full tracks with ads; the native path stays Premium-only. If YouTube starts requiring a PoToken for Premium sessions, the canary fails, the app switches to the fallback player, and 3.3 is reopened.

