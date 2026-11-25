# InnerTube

> **When to read this:** adding or changing an InnerTube request, a parser or a mutation, recording fixtures, or chasing a `LogParserDrift` warning.

**Status:** Planned (Phase 1). Recon lands in Phase 0 (0.3), parsers and mutations in Phase 2.

## Request path

```mermaid
flowchart LR
    CALL["Engine call<br/>e.g. Browse home"] --> RL["RateLimiter<br/>token bucket + jitter"]
    RL --> CL["Client.Post endpoint, body"]
    CB["ContextBootstrap<br/>ytcfg, daily TTL"] -->|"INNERTUBE_CONTEXT<br/>WEB_REMIX + clientVersion"| CL
    AUTH["Auth<br/>SAPISIDHASH, AuthUser"] --> CL
    CL --> HC["HttpClient<br/>libcurl, schannel, HTTP/2"]
    HC --> YTM[("music.youtube.com<br/>/youtubei/v1/...")]
    YTM --> MAP{"status"}
    MAP -- 200 --> P["Parser<br/>JsonPath navigator"]
    MAP -- 401 --> RA["re-auth"]
    MAP -- 403 --> FB["Forbidden / BotCheck"]
    MAP -- 429 --> BO["backoff + retry"]
    P --> M["Canonical model<br/>validated vs metadata_schema.json"]
    P -. "missing path" .-> DR["LogParserDrift"]
```

## Context bootstrap

Once a day the engine fetches the music.youtube.com HTML and parses `ytcfg.set({...})` for: client version, `visitorData`, API key, player JS URL, `signatureTimestamp`, logged-in and Premium flags. The result is cached with a TTL.

## Headers

| Header | Source |
|---|---|
| `Authorization: SAPISIDHASH …` | `AUTH.md` |
| `X-Goog-AuthUser` | AccountManager (brand/AuthUser switching) |
| `X-Goog-Visitor-Id` | ytcfg `visitorData` |
| `X-Origin` | `https://music.youtube.com` |

## Endpoint and parser map

| Surface | Endpoint / id | Task |
|---|---|---|
| Home | `browse` `FEmusic_home` + continuations | 2.3.1 |
| Explore | new releases, charts, moods and genres | 2.3.2 |
| Library | playlists, songs, albums, artists, subscriptions | 2.3.3 |
| Liked songs | `browse` `VLLM` | 2.3.4 |
| History | `browse` history | 2.3.5 |
| Playlist | `browse` `VL…`, >5000 tracks via continuations | 2.3.6 |
| Album | `browse` `MPREb…` | 2.3.7 |
| Artist | `browse` `UC…` (top songs, albums, singles, videos, similar) | 2.3.8 |
| Search | `search` with filter params, plus suggestions | 2.3.9 |
| Watch | `next` (up next, related browseId, lyrics browseId) | 2.3.10 |
| Lyrics | `browse` `MPLYt…` | 2.3.11 |
| Queue | `music/get_queue` | 2.3.12 |
| Account | `account/account_menu` | 1.7.1 |

Shared renderer helpers: `musicResponsiveListItemRenderer`, `musicTwoRowItemRenderer`, `musicShelfRenderer`, `musicCarouselShelfRenderer`, thumbnails, runs and navigation endpoints.

**Mutations** (each with a self-reverting live test): like/dislike/remove-like, playlist create/delete, edit playlist add/remove/move by `setVideoId`, album add/remove via feedback tokens, artist subscribe/unsubscribe, remove from history.

## Fixtures workflow

```mermaid
flowchart LR
    LIVE["ytm-cli raw / recorder"] --> RAW["local/ raw capture<br/>gitignored"]
    RAW --> SCR["tools/fixture-scrubber<br/>names, IDs, tokens, cookies"]
    SCR --> FX["tests/fixtures/"]
    FX --> T["fixture tests + LIVE_ smoke tests"]
```

## Tasks (from the plan)

- [ ] 0.3 Recon: capture every surface, record `INNERTUBE_CONTEXT`, headers and player JS URL (screenshots to `local/reference/`)
- [ ] 1.1 HttpClient: keep-alive pool, cookie jar, retry with backoff and jitter, 429/503, proxy, `LogNet` with redaction
- [ ] 1.5 ContextBootstrap with TTL cache
- [ ] 1.6 Client: `Post`, error mapping, continuation helper, global rate limiter
- [ ] 1.8 `ytm-cli raw`, fixture-recorder, fixture-scrubber
- [ ] 2.1 Canonical models + `resources/metadata_schema.json`
- [ ] 2.2 Parser framework (`JsonPath`, `LogParserDrift`, renderer helpers)
- [ ] 2.3 Read parsers (table above), 2.4 mutations
- [ ] 2.5 `ytm-cli browse …` dumps canonical JSON validated against the schema

## Account safety

Every request goes through the global `RateLimiter`. No bursts, no tight loops, no parallel floods.

## Drift log

Append an entry here (and in `TROUBLESHOOTING.md`) whenever YTM changes a response shape.

| Date | Surface | What changed | Parser fix commit |
|---|---|---|---|
| | | | |

## Open questions / to fill in during implementation

- Recon results: current `clientVersion`, exact headers YTM sends, player JS URL format.
- Rate limiter numbers (bucket size, refill rate, jitter range) that look human.
- Browse ids and params for explore, charts and moods.
- Search filter `params` values for each chip.
- Whether `music/get_queue` needs a playlist id, video ids, or both.
