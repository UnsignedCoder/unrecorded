# InnerTube

> **When to read this:** adding or changing an InnerTube request, a parser or a mutation, recording fixtures, or chasing a `LogParserDrift` warning.

**Status:** Read parsers (2.3) and mutations (2.4) implemented, fixture-tested and live-verified against the Premium account on 2026-11-26.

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
    MAP -- 429 --> BO["backoff + retry<br/>(reads only, ADR-0236)"]
    P --> M["Canonical model<br/>validated vs metadata_schema.json"]
    P -. "missing path" .-> DR["LogParserDrift"]
```

## Context bootstrap

Once a day the engine fetches the music.youtube.com HTML and parses `ytcfg.set({...})` for: client version, `visitorData`, API key, player JS URL, `signatureTimestamp`, logged-in and Premium flags. The result is cached with a TTL.

## Recon results (2026-11-25, Phase 0.3, from the signed-in Premium session in Chrome)

| Item | Observed | Engine use |
|---|---|---|
| `INNERTUBE_CLIENT_NAME` | `WEB_REMIX` | context `client.clientName` |
| `INNERTUBE_CLIENT_VERSION` | `1.20261124.13.00` (format `1.YYYYMMDD.NN.NN`, changes ~daily) | **Never hardcode it.** ContextBootstrap reads it from ytcfg, with this value as the last-resort fallback |
| `INNERTUBE_CONTEXT` top-level keys | `client`, `user`, `request`, `clickTracking` | send `client` (+ `user` for AuthUser/brand) |
| `context.client` keys | `hl, gl, remoteHost, deviceMake, deviceModel, visitorData, userAgent, clientName, clientVersion, osName, osVersion, originalUrl, platform, clientFormFactor, configInfo, userInterfaceTheme, timeZone, browserName, browserVersion, acceptHeader, deviceExperimentId, rolloutToken` | send the stable subset: `hl, gl, clientName, clientVersion, visitorData, platform: DESKTOP, userAgent, timeZone` (don't forge `remoteHost`) |
| Locale | `hl=en-GB`, `gl=NG` | read from ytcfg (user's account locale), overridable in Settings |
| Endpoint form | `POST https://music.youtube.com/youtubei/v1/browse?prettyPrint=false` | all InnerTube calls use `?prettyPrint=false` (smaller payloads). API key present in ytcfg but not needed in the URL for authenticated web calls |
| Premium flag | ytcfg `IS_SUBSCRIBER: true` | **AccountManager Premium detection (1.7.2)**: read in ContextBootstrap |
| Player config | `WEB_PLAYER_CONTEXT_CONFIGS.WEB_PLAYER_CONTEXT_CONFIG_ID_MUSIC_WATCH.jsUrl` = `/s/player/<playerId>/player_es6.vflset/<locale>/base.js` (playerId `b485e332` on this date) | PlayerJsCache key = playerId. `signatureTimestamp` wasn't exposed on the home page: extract `signatureTimestamp:NNNNN` from base.js itself (Phase 3) |
| Session | `SESSION_INDEX: 0`, `DELEGATED_SESSION_ID` absent (not a brand account), `DATASYNC_ID` and `VISITOR_DATA` present | AuthUser=0 default; DataSyncId bound to PoToken (Phase 3) |
| Telemetry | `youtubei/v1/log_event` (blocked by the user's ad blocker in Chrome) | the engine never sends `log_event`. Only `playbackTracking` URLs (4.9) are hit so history and recommendations keep working |

**UI reference (home):** guide sidebar = Home, Explore, Library, "New playlist" button, then the user's pinned and auto playlists (Liked music, New episodes, Episodes for later) and their own playlists. Home has mood chips (Podcasts, Relax, Work out, Energise, Party, Commute, Romance, Sad, Focus, Feel good, Sleep), then shelves starting with "Listen again". Top bar: search with suggestions listbox, "Connect to a device" (cast), History, avatar menu.

**Recon notes:** the Chrome tab's renderer kept freezing (script injection timeouts of 5–45s), so screenshots and simulated clicks were unreliable. Full response bodies weren't captured in the browser. Fixtures come from the engine itself in Phase 1 (`ytm-cli raw` + `tools/fixture-recorder`), which also proves our own request path. Per-page UI screenshots are taken in Phase 7 as each page is built.

## Headers

| Header | Source |
|---|---|
| `Authorization: SAPISIDHASH …` | `AUTH.md` |
| `X-Goog-AuthUser` | the active `AccountIdentity` (1.7.3), not ytcfg `SESSION_INDEX`; a brand account adds `X-Goog-PageId` and `context.user.onBehalfOfUser` (see AUTH.md, Accounts and brand accounts) |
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
| Playlist | `browse` `VL…`, >5000 tracks via continuations. Since 2026-11 the shelf's last item is a `continuationItemRenderer` whose endpoint is a `commandExecutorCommand` (a "Reload for updates" popup plus the `continuationCommand`); the token is read from whichever command carries it (before that fix every playlist stopped at 100 tracks). The header's second subtitle can lead with a view count ("2.8k views • 427 tracks • 23 hours"), which is skipped. `GetPlaylistFirstPage` / `GetPlaylistContinuation` let the UI fetch batch by batch (ADR-0037) | 2.3.6 |
| Album | `browse` `MPREb…` | 2.3.7 |
| Artist | `browse` `UC…` (top songs, albums, singles, videos, similar) | 2.3.8 |
| Search | `search` with filter params, plus suggestions. Unfiltered results arrive as a flat run of `itemSectionRenderer` rows (late 2026) and are grouped by kind (ADR-0030); a filtered search is one `musicShelfRenderer` | 2.3.9 |
| Watch | `next` (up next, related browseId, lyrics browseId) | 2.3.10 |
| Lyrics | `browse` `MPLYt…` | 2.3.11 |
| Queue | `music/get_queue` | 2.3.12 |
| Account | `account/account_menu` | 1.7.1 |

Shared renderer helpers: `musicResponsiveListItemRenderer`, `musicTwoRowItemRenderer`, `musicShelfRenderer`, `musicCarouselShelfRenderer`, thumbnails, runs and navigation endpoints.

**Mutations** (each with a self-reverting live test, `LiveMutations.*`, see `docs/TESTING.md`):

| Task | MusicApi call | Endpoint and body | How the state is read back |
|---|---|---|---|
| 2.4.1 like / dislike / remove-like | `RateTrack(videoId, Like/Dislike/Indifferent)` | `like/like`, `like/dislike`, `like/removelike` with `target.videoId` | `next` → `playerOverlays…likeButtonRenderer.likeStatus` (`WatchNext::CurrentLike`) |
| 2.4.2 playlist create / delete | `CreatePlaylist`, `DeletePlaylist` | `playlist/create` (`title, description, privacyStatus`), `playlist/delete` | `browse VL…` (the deleted one no longer has a track shelf) |
| 2.4.3 add / move / remove | `EditPlaylist` | `browse/edit_playlist`: `ACTION_ADD_VIDEO`, `ACTION_MOVE_VIDEO_BEFORE` (`setVideoId`, `movedSetVideoIdSuccessor`), `ACTION_REMOVE_VIDEO` (`setVideoId`, `removedVideoId`) | `Track::SetVideoId` order on the playlist page |
| 2.4.4 album in library | `RatePlaylist(audioPlaylistId, Like/Indifferent)` | `like/like` / `like/removelike` with `target.playlistId` = the album's `OLAK5uy_…`. Not a feedback token: the album header's "Save to library" `toggleButtonRenderer` carries this `likeEndpoint` | `Album::bInLibrary` (the toggle's `isToggled`) |
| 2.4.5 subscribe | `SetSubscribed(channelId, bool, token, params)` | `subscription/subscribe` with `channelIds` and the button's `params`; `subscription/unsubscribe`. The channel is the subscribe button's `channelId`, which differs from the artist page id | `Artist::bSubscribed`, a moment later |
| 2.4.6 remove from history | `SendFeedback({token})` | `feedback` with the row's `REMOVE_FROM_HISTORY` menu token (`Track::FeedbackHistoryRemoveToken`) | the history page, after a lag of seconds |

**Retries never repeat a mutation (ADR-0236).** `HttpClient` retries a request twice on a timeout, a dropped connection, 429 or 5xx, but only if it is idempotent. `InnerTubeClient::IsReadOnlyEndpoint` names the reads (`browse`, `next`, `search`, `player`, `music/get_queue`, `music/get_search_suggestions`, `account/account_menu`, `account/accounts_list`); every other endpoint, including any added later, is sent as `HttpReplay::NotIdempotent` and is retried only when the connection never opened (DNS or connect failure), because a retry after the server may have acted would create a second playlist or add a track twice. A 401 still gets one context refresh and one resend for every endpoint: the server refused it, so nothing changed. A mutation that times out is reported as failed even though it may have happened on the server; the next read of that page shows the real state. A failed action the user repeats is a decision they make, not one the engine makes for them.

```mermaid
flowchart LR
    F["attempt failed"] --> I{"read endpoint?"}
    I -- yes --> R1{"timeout, network,<br/>429 or 5xx?"}
    R1 -- yes --> RT["back off, retry (max 2)"]
    R1 -- no --> E["return"]
    I -- no --> R2{"connection never opened?<br/>(DNS / connect)"}
    R2 -- yes --> RT
    R2 -- no --> E
```

**Recorded fixtures:** every read parser has a real, scrubbed and shrunk capture in `tests/fixtures/recorded/` (`RecordedFixtures.*`) and a `LIVE_` smoke test (`LiveParsers.*`). Observations from the 2026-11-26 recording: a bare `next` (no playlist or radio) returns just the track; the library songs tab starts with a "Shuffle all" row (no video) and the playlists grid with the "New playlist" tile (no browse id); the whole history of a young account fits one page with no continuation.

## Fixtures workflow

```mermaid
flowchart LR
    LIVE["ytm-cli raw / recorder"] --> RAW["local/ raw capture<br/>gitignored"]
    RAW --> SCR["tools/fixture-scrubber<br/>names, IDs, tokens, cookies"]
    SCR --> FX["tests/fixtures/"]
    FX --> T["fixture tests + LIVE_ smoke tests"]
```

## Tasks (from the plan)

- [x] 0.3 Recon: `INNERTUBE_CONTEXT`, client version, endpoint form, player JS URL, Premium flag recorded above. Response-body fixtures moved to 1.8 (engine-side capture); per-page screenshots moved to Phase 7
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

- Exact request headers the web client sends (the network tool doesn't expose headers): confirm in Phase 1 by comparing our requests' acceptance.
- Rate limiter numbers (bucket size, refill rate, jitter range) that look human.
- Browse ids and params for explore, charts and moods.
- Search filter `params` values for each chip.
- Whether `music/get_queue` needs a playlist id, video ids, or both.
