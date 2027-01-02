# Engine API

> **When to read this:** adding or changing a command or event that a UI uses, or syncing the `ui/web` branch after an API change.

**Status:** **v1 frozen 2026-11-26, now v24** (`EngineApiVersion = 24`; v16 to v18 were taken by parallel branches, tag `engine-api-v1`). Headers: `engine/Public/Api/EngineApi.h` and `engine/Public/Api/Events.h`, plus the model, queue and playback types they use. Implementation: `engine/Private/Api/Engine.cpp`.

## Contract shape

```mermaid
flowchart LR
    subgraph UIS["UI adapters"]
        QT["Qt EngineBridge<br/>QObject facades, models"]
        WEB["ui/web<br/>JSON-RPC 2.0 over postMessage"]
    end
    subgraph ENG["engine/ no Qt types"]
        API["EngineApi.h<br/>commands, return immediately"]
        MOD["Models.h<br/>Track, Album, Artist, ..."]
        EV["Events.h<br/>typed events"]
        BUS["EventBus"]
    end
    QT -->|commands| API
    WEB -->|"commands via web-shell"| API
    API --> BUS
    BUS --> EV
    EV -->|"queued to GUI thread"| QT
    EV -->|"pushed as JSON-RPC notifications"| WEB
```

## Startup

```mermaid
sequenceDiagram
    participant UI
    participant E as Engine
    participant P as TaskPool
    UI->>E: Create(options)
    E-->>UI: engine (session loaded, queue restored)
    E->>P: warm start metadata.json
    P-->>UI: LibraryUpdated
    P->>P: account_menu (signed in)
    P-->>UI: AccountChanged
    P->>P: ChooseBackend (+ canary if native is possible)
    P-->>UI: BackendChanged
```

## Command lifecycle

```mermaid
sequenceDiagram
    autonumber
    participant UI
    participant API as EngineApi
    participant POOL as TaskPool
    participant BUS as EventBus
    UI->>API: command, e.g. Play videoId, context
    API-->>UI: returns immediately, future or request id
    API->>POOL: run on worker
    POOL->>BUS: Publish event
    BUS-->>UI: event marshalled to UI thread
```

## Rules

- Public headers live in `engine/Public/Api/` (`EngineApi.h`, `Events.h`), next to `engine/Public/Model/Models.h`. The repo uses `Public/`/`Private/` feature folders, not `include/ytm/`. **No Qt types**, so the same contract serves Qt and `ui/web`.
- Commands never block the caller. **Results come back through a `Completion<T>` callback** (`std::function<void(Result<T>)>`), called on an engine worker thread. Ongoing state comes as events. This is the answer to the old open question: a callback maps one-to-one to a JSON-RPC response (request id → completion), and the Qt bridge queues it to the GUI thread.
- `PlaybackController` commands (`Play`, `Seek`, ...) are fire-and-forget. Their effect shows up as `PlaybackChanged`.
- Models extend the doc's track schema (`video_id, title, artists[], album{}, duration_seconds, duration_label, explicit, thumbnail_url, set_video_id`) with `like_status, is_available, feedback_tokens`.
- Secrets (cookies, tokens) never cross this boundary.
- Every change is versioned and logged in the changelog below. The `ui/web` branch merges `main` after every API change, and its TypeScript client is regenerated from this API.

## Command groups

| Group | v1 commands (`Engine::`) |
|---|---|
| Lifecycle | `Create(EngineOptions)` (fast; account, library warm start and backend choice run in the background), `Events()` |
| Account | `IsSignedIn()`, `GetAccount()`, `SignIn(Completion<AccountInfo>)` (opens the login window on its own thread), `SignOut(Completion<void>)`, `GetBackendDecision()` |
| Browse | `Browse(browseId)`, `BrowseContinuation(token)`, `GetCachedPage(browseId, params)` (v14, synchronous), `GetPlaylist(id)`, `GetAlbum(id)`, `GetArtist(channelId)`, each with `Completion<Page>` |
| Search | `Search(query, chipParams)`, `GetSearchSuggestions(partial)`, `SearchLibrary(query, playlistId?)` (synchronous, local, under 5 ms) |
| Library | `GetLibrary()` (immutable snapshot), `SyncLibrary(Completion<int>)` |
| Playback | `PlayTracks(tracks, start, context)`, `PlayRadio(videoId)`, then `Playback()`: `PlayCurrent`, `PlayIndex`, `Next`, `Previous`, `TogglePause`, `Seek`, `Stop`, `SetVolume`, `GetSnapshot`, `IsPlayable`. v22: the sleep timer `SetSleepTimer`, `SetSleepTimerEndOfTrack`, `CancelSleepTimer`, `GetSleepTimer` |
| Queue | `Queue()` (thread-safe `QueueModel`: `PlayNext`, `AddToQueue`, `Move`, `Remove`, `ClearUpcoming`, `SetShuffle`, `SetRepeat`, `GetItems`, `GetRevision`). Persisted to `queue.json` |
| Mutations | `RateTrack`, `CreatePlaylist`, `DeletePlaylist`, `EditPlaylist(PlaylistEdit[])`, `SetSubscribed` |
| Lyrics | `GetLyrics(videoId)`: plain YTM lyrics (v1). v4: `GetSyncedLyrics(videoId)` (provider chain + cache, `Lyrics::Document`), `SetLyricsOffset(videoId, ms)`, `SetLrclibEnabled(bool)`, `GetPlaybackPosition()` (sample clock, per frame) with `Lyrics::Locate` |
| Images | `GetThumbnail(url, sizePx)` (allowlisted image hosts, disk + memory cache) |
| History (v3) | `GetListeningHistory`, `DeleteHistoryPlay`, `ClearListeningHistory` (local, work signed out) |
| Settings | The app owns `settings.json` (SettingsBridge). v3 adds `EngineOptions::OutputDeviceId / bNormalizeLoudness / CrossfadeSeconds` (read at startup) and live `SetLoudnessNormalization`, `SetCrossfadeSeconds`, `SetAudioCacheLimit`. v20 adds `bGapless` / `SetGapless`. v22 adds the network policy: `EngineOptions::MeteredQuality / bMeteredPrefetch / bDownloadsUnmeteredOnly / DownloadQuality` and live `SetNetworkPolicy`, `GetNetworkPolicy` |
| Offline (v3) | `GetAudioCacheInfo()` (size, folder, downloads; no file names; `PinnedBytes` since ADR-0240: downloads sit outside the size limit), `ClearAudioCache(done)` (downloads kept), `SetDownloaded(videoId, bool, done)` (fetches first if needed; NotSignedIn signed out), `IsDownloaded(videoId)` |
| Jam | Not in v1 (Phase 10 adds it as v2) |
| Migration (v17) | `Migration()` returns `MigrationService`: `ConnectSpotify`, `LoadFromSpotify`, `ImportExport`, `StartMigration`, `Pause`/`Resume`/`Cancel`, review (`GetReviewItems`, `ResolveReview`, `SearchForReview`, `ApplyReview`), sync (`PreviewSyncSetup`, `ConfirmSyncSetup`, `SetSyncEnabled`, `SyncNow`, `PreviewSyncNow`, `ResolvePending`, `UndoLastSync`). See `docs/engine/MIGRATION.md` |
| Connect (v18) | `Connect()` → `ConnectClient`: `Start(plan)`, `SetDeviceInfo`, `SetLocalVolume`, `AddDevice`, `CancelPairing`, `ApprovePairing`, `DeclinePairing`, `JoinWithCode`, `DismissPairing`, `RemoveDevice`, `LeaveGroup`, `TransferTo`, `SendCommand`, `RequestQueue`, `GetSnapshot` |

## Event catalogue

| Event (`Events::`) | Payload | Emitted when |
|---|---|---|
| `AccountChanged` | bSignedIn, AccountInfo (name, handle, photo, premium; never secrets) | startup, sign-in, sign-out |
| `BackendChanged` | BackendDecision (choice, reason, bShowBanner) | startup decision, and after sign-in or sign-out |
| `PlaybackChanged` | PlaybackSnapshot (item, state, position, duration, source, ad, online, last error) | every state change, plus about 1 Hz while loaded |
| `PlaybackInstance` | PlaybackInstanceEvent (Started/Progress/Paused/Resumed/Seeked/Ended) | see the rows below |
| `QueueChanged` | revision | the queue revision changed: every queue mutation (checked on every playback publish). `revision` backs AI optimistic concurrency |
| `NetworkChanged` | bOnline | NetworkMonitor flips |
| `NetworkPolicyChanged` (v22) | NetworkPolicyDecision (kind, Data Saver, stream quality, prefetch, downloads, download quality) | startup, and when the network kind, Data Saver, online state or the policy settings change the decision |
| `SleepTimerChanged` (v22) | SleepTimerState (mode, remaining, length, fading), bEnded | start, cancel, each whole second of the remaining time, the fade, and the end |
| `LibraryUpdated` | snapshot | warm start, then each sync that changed something (`library-updated`) |
| `LibrarySyncProgress` | stage, done, total, finished, error | during SyncLibrary |
| `PlaybackInstance`/Started | instance_id, item (track + source), backend source, media_ms | A new play instance begins (each replay or repeat-one gets a new id). **Implemented for v1** (AI_AND_MCP §5) |
| `PlaybackInstanceProgress` | instance_id, rendered_media_ms_delta | Media time actually rendered to the device (crossfade overlap counted per track; ±2% rate = media time) |
| `PlaybackInstancePaused` / `Resumed` | instance_id, reason (user, device_lost, suspend) | Counting stops or resumes |
| `PlaybackInstanceSeeked` | instance_id, from_ms, to_ms, by_user | Jam hard seeks have by_user = false |
| `PlaybackInstanceEnded` | instance_id, reason (completed, skipped, replaced, stopped, error) | The instance closes |
| `JamChanged` (v8) | `JamClientSnapshot`: connection, room (participants, now playing, queue, playback, recent chat), self id, is-host, share link, sync status, resyncing, limits, end reason | Any Jam state change, at most about 1 Hz for sync-only changes. Never carries host or participant tokens |
| `JamChat` (v8) | `JamChatMessage` | A live chat line (the backfill comes inside the snapshot). Plain text from another person |
| `JamReactions` (v8) | `[JamReaction{emoji, count, from}]` | A `reaction_burst` (floating emoji) |
| `MigrationChanged` (v17) | `MigrationSnapshot`: Spotify connection (name only), source counts, job phase and counts, current item, sync pairs and pending plans | Any migration or sync change, at most about 3 per second during a job. Never carries a token, code or verifier; every title is untrusted plain text |
| `ConnectChanged` (v18) | `ConnectSnapshot`: connection, has-group, server and trust, remote URL, self id and name, devices (name, type, can-play, active, state, now playing, position at `SnapshotWallMs`, volume, modes), active device, pairing (stage, code, QR text, expiry, check code, peer), transfer, remote queue | Any Connect change. Never the group secret, token or pairing key |
| `ConnectNoticeRaised` (v18) | `ConnectNotice{text, error}` | Transfers, failed commands, removal. Text is ours |
| `ConnectVolumeRequested` (v18) | volume 0..100, optional mute | Another device asked this one for a volume; the app applies it |
| `JamNoticeRaised` (v8) | `JamNotice{kind, text, retry_after_ms}` | "You're the DJ now", rate limited, refused command, the Jam ended. Text is ours, never server text |

## Tasks (from the plan)

- [x] 6.1 Engine API freeze v1 (`EngineApi.h` + this doc), tag `engine-api-v1`
- [ ] 12.2.3 Generated TypeScript client and types for `ui/web`
- [ ] 12.4 Versioning and changelog kept current

## Changelog

> **Version numbers on parallel branches:** `phase/13-assistant` adds v10 on top of mainline v9; the numbers are reconciled when branches merge.

### v24 (2027-01-01: downloads that resume, ADR-0354 to ADR-0356, Phase 14.7.2)

> Branch `phase/14-downloads`. Other branches may also take v24. Reconcile at merge.

Additions, plus three behaviour changes.

| Addition | What for |
|---|---|
| `DownloadTrack`, `Engine::QueueDownloads(tracks)` | `DownloadTracks` with each track's title, artists and cover, kept in the sealed inventory |
| `DownloadState`, `DownloadItem`, `GetDownloadItem(id)`, `GetDownloadItems()` | One track's state, bytes and error; the running track, the queue in order, then the failed ones |
| `DownloadSummary`, `GetDownloadSummary()` | Counters and the running track, without copying the queue |
| `RetryDownloads()`, `CancelDownloads()`, `RemoveAllDownloads(done)` | Failed ones again; drop what isn't finished; delete everything |
| `SetDownloadsSuspended(b)`, `EngineOptions::bDownloadsSuspended` | The platform's gate: Android lifts it only inside a job or service (ADR-0355). Off on the desktop |
| `EngineOptions::DownloadOpener` | Tests and debug fixtures: where downloads come from instead of YouTube |
| `Events::DownloadItemChanged{Item}` | A state change or new bytes (about 4 per second); `nullopt` when many changed |
| `NetworkPolicyDecision::bBackgroundSync` | Off under Data Saver on mobile data: no automatic library syncs (ADR-0356) |

- Unfinished downloads survive a restart and continue from the bytes on disk.
- `SetDownloaded(id, true)` joins the queue, and `done` runs when that track is finished, failed or cancelled. It is still refused with `NetworkUnavailable` while the policy holds downloads (ADR-0343); `QueueDownloads` waits instead.
- `NetworkPolicyChanged` is also sent when only the settings changed.

### v23 (2027-01-01: the Android media service, ADR-0330 to ADR-0332, Phase 14.3)

> Branch `phase/14-playback`, written as v21 and moved on top of v22 at the merge.

Additions only. Desktop callers compile and behave as before.

| Addition | What for |
|---|---|
| `EngineOptions::OutputGate` (`PlayerOptions::OutputGate`) | Asked right before the native player opens or restarts its output; Android passes the foreground-service gate (ADR-0331). Null = always allowed. On Android the stream also stops on pause, so every resume passes the gate |
| `PlaybackController::SetDuckGain`, `GetDuckGain` | Audio-focus ducking (ADR-0332), an amplitude factor. It composes with the volume, the Connect fade and the v22 sleep fade: the output volume is `Volume * FadeGain * SleepGain * cbrt(Duck)` |
| `PlaybackSessionState` (`engine/Public/Playback/PlaybackSessionState.h`) | What a system media session shows, from a `PlaybackSnapshot` (ADR-0330); the same mapping as the desktop's `MediaSessionState` |
### v22 (2026-12-31: the network policy and the sleep timer, ADR-0342 to ADR-0346, Phase 14.7.1 and 14.8.3)

> Branch `phase/14-engine-v21`. ROADMAP called both features "v21", but v21 had already shipped with the platform host, so they share v22. Other branches may also take v22. Reconcile at merge.

Additions, plus two behaviour changes.

| Addition | What for |
|---|---|
| `AudioQuality::High` | An explicit "best available" (same formats as `Auto`) that Data Saver doesn't cap. `network.mobile_quality = high` |
| `NetworkPolicySettings`, `NetworkConditions`, `NetworkPolicyDecision`, `DecideNetworkPolicy` (`engine/Public/Net/NetworkPolicy.h`) | The policy table (ADR-0342): quality, prefetch and downloads per network kind and Data Saver |
| `EngineOptions::MeteredQuality` (Normal), `bMeteredPrefetch` (false), `bDownloadsUnmeteredOnly` (true), `DownloadQuality` (none: the stream quality) | The phone's settings at startup. `UnmeteredQuality` comes from the existing `Quality` |
| `Engine::SetNetworkPolicy(settings)`, `GetNetworkPolicySettings()`, `GetNetworkPolicy()` | Live change, and what applies now |
| `Events::NetworkPolicyChanged{Decision}` | The decision changed (network kind, Data Saver, online, or the settings) |
| `SleepTimerMode`, `SleepTimerState` (`engine/Public/Playback/SleepTimer.h`) | Off, a duration or the end of the track; the remaining time, the length and whether it is fading |
| `Engine::SetSleepTimer(length)` (1 s to 24 h, clamped), `SetSleepTimerEndOfTrack()`, `CancelSleepTimer()`, `GetSleepTimer()` | The sleep timer (ADR-0344, ADR-0345). Starting replaces a running timer |
| `Events::SleepTimerChanged{State, bEnded}` | Start, cancel, each whole second of the remaining time, the fade starting, and the end (`bEnded` true when it paused or stopped the music) |

Behaviour:

- Streaming quality, prefetch and downloads follow the network (ADR-0342, ADR-0343). On Wi-Fi or Ethernet nothing changes. On a metered network (Android only: the desktop always reports unmetered) the stream uses `MeteredQuality`, prefetch is off unless `bMeteredPrefetch`, and Data Saver turns prefetch off and caps `Auto` at `Normal`. Downloads wait for an unmetered network unless `bDownloadsUnmeteredOnly` is false: queued ones hold (`DownloadProgress::bWaitingForNetwork`), a running one is cancelled and re-queued, and `SetDownloaded(id, true)` fails with `NetworkUnavailable` and a message. Prefetch now downloads at the stream quality (it used `Auto` before).
- The sleep timer fades the output over its last 10 s through the controller's gain (`PlaybackController::SetSleepGain`, separate from volume and the Connect fade), then pauses. "End of track" lets the track finish (counted as Completed), skips the crossfade/gapless transition, stops, and cues the next queue item at 0:00.

Engine-internal: `NetworkMonitor::SetConditionsCallback`, `NativeBackend::SetQuality`, `PlaybackController::SetPrefetchAllowed`/`SetStopAfterTrack`/`SetStoppedAfterTrackCallback`/`SetSleepGain`, `OfflineDownloader::SetHeld`, `DownloadStream(..., Quality)`. For `ui/web`: `setNetworkPolicy`, `setSleepTimer`, `setSleepTimerEndOfTrack`, `cancelSleepTimer` and the two events map one to one.

### v21 (2026-12-30: the platform host, ADR-0251, Phase 14.1)

> Branch `phase/14-engine-seams`; other branches may also take v21. Reconcile at merge.

Additions only. Desktop callers compile and behave as before.

| Addition | What for |
|---|---|
| `Engine::Create(Options, std::shared_ptr<IAndroidHost> Host = nullptr)` | Android passes its JNI `AndroidHost`; the desktop passes nothing. With a host, online/offline follows `IAndroidHost::SetNetworkListener` (no polling thread). The engine clears the listener first thing in its destructor |
| `Engine::IsOnline()` | The current online state (the Android UI needs it before the first `NetworkChanged`) |
| `engine/Public/Api/IAndroidHost.h` | The interface (Keystore seal/open, network state and listener, proxy, system CA roots, jsbox attach, exit reasons). Only the network part is used yet; the rest arrives with 14.1.2, 14.1.3 and the jsbox work. Tests use `tests/engine/Api/FakeAndroidHost.h` |

Engine-internal: `NetworkMonitor` gained a host-driven mode (`NetworkMonitor::HostDriven`, `SetOnline`); its poll loop is portable and `QueryOnline` is per platform (POSIX reports online). For `ui/web`: nothing to map (`isOnline` may mirror `IsOnline`).

### v20 (2026-12-28: gapless and crossfade wired to the queue, ADR-0247)

> v19 is the newest number on this branch's base; other branches may also take v20. Reconcile at merge.

Additions, plus one behaviour change.

| Addition | What for |
|---|---|
| `EngineOptions::bGapless` (default true) | `playback.gapless` at startup |
| `Engine::SetGapless(bool)` | Live change. It matters only with crossfade 0 |

Behaviour: `CrossfadeSeconds` / `SetCrossfadeSeconds` and gapless now take effect. Near the end of a track on the native player, the queue's next item is resolved and queued, then starts crossfaded or gaplessly (`docs/engine/AUDIO_PIPELINE.md` "Gapless and crossfade"). At that switch, `PlaybackInstanceEnded` (Completed, at the hand-over position) and `PlaybackInstanceStarted` follow each other with no `Loading` snapshot in between, and the snapshot's `Current` changes when the new track becomes audible. No transition on the WebView2 fallback or during a Jam: tracks switch there as before. Engine-internal additions: `IPlaybackBackend` transition hooks (`SupportsTransitions`, `PrepareNext`, `QueueNext`, `CancelNext`, `AdoptNext`, `GetHandOverPosition`, `SetTrackChangedCallback`, all with "unsupported" defaults), `QueueModel::AdvanceTo`, `PlaybackController::SetGapless`/`SetCrossfade`/`GetTransitionPlan`, `Player::CancelNext`/`HasQueuedNext`/`GetHandOverPosition` and the optional loudness on `Player::QueueNext`. For `ui/web`: `setGapless` maps one to one.

### v19 (2026-11-28: albums and artists on disk, ADR-0211)

> v16 is mainline's and v17/v18 belong to other branches; this branch takes v19 and the numbers are reconciled at merge.

Additions, plus one behaviour change. `engine/Public/Cache/DetailPageCache.h` (`CachedAlbum`, `CachedArtist`, `DetailPageCache`); see `docs/engine/CACHE_AND_ENCRYPTION.md` "Album and artist cache".

| Addition | What for |
|---|---|
| `Engine::GetCachedAlbum(browseId) → std::optional<CachedAlbum>` | Synchronous, memory only: the album the last successful `GetAlbum` returned for this id as this identity, with `SavedAtMs`. Render at once, `GetAlbum` again when stale |
| `Engine::GetCachedArtist(channelId) → std::optional<CachedArtist>` | The same for `GetArtist`; a subscribe made since is patched in |
| `Models.h`: `AlbumFromJson`, `ArtistFromJson` | Type-checked inverses of `ToJson` (the cache reads its file with them) |

Behaviour: every successful `GetAlbum` and `GetArtist` also stores its result (under the id asked for) in `cache/details<suffix>.json`, read at startup after `pages<suffix>.json` and on every identity switch, cleared on sign-in and sign-out; a successful `SetSubscribed` updates the cached artist. For `ui/web`: `getCachedAlbum` / `getCachedArtist` map one to one.

### v18 (2026-11-28: Unrecorded Connect, plan 10.10, ADR-0200 to ADR-0205)

Additions only (v16 and v17 are other branches' numbers; reconcile at merge). Behaviour: `docs/jam/CONNECT.md`.

| Addition | What for |
|---|---|
| `Engine::Connect()` → `ConnectClient&` (`Connect/ConnectClient.h`) | Pairing, presence, transfers, remote control. Created on first use with the install key; sends nothing until the device is in a group |
| `Events::ConnectChanged{ConnectSnapshot}`, `ConnectNoticeRaised{ConnectNotice}`, `ConnectVolumeRequested{Volume, bMuted}` | See the event table |
| `PlaybackController::SetFadeGain(float)` | The sender's handoff fade, on top of the user's volume |
| `IConnectPlayer` (`Connect/ConnectTypes.h`), `EngineConnectPlayer`, `SimulatedConnectPlayer` | The player Connect drives; `OnRemoteAuthority(bool)` tells it another device plays (ADR-0205) |
| `JamIdentity::SignConnectHello`, `ConnectHelloSigningInput` | The Connect hello (distinct prefix from the Jam's) |
| `Hash::HkdfSha256`, `X25519` (`Crypto/X25519.h`), `QrCode` (`Connect/QrCode.h`) | Connect crypto and the pairing QR |
| `JamProtocol::Validate` also knows `connect_events`, `connect_commands`, `connect_e2e` | The same embedded schemas as the server |

For `ui/web`: `connectChanged`, `connectNotice`, `connectVolumeRequested` notifications map one to one; the snapshot's `Pairing.Code`/`QrText` are for display on this device only.

### v17 (2026-11-28: Spotify migration and two-way sync, ADR-0191 to ADR-0195)

Additive. Mainline took v16 in parallel; this branch is v17. See `docs/engine/MIGRATION.md`.

| Change | What for |
|---|---|
| `Engine::Migration()` → `MigrationService&` (`Migration/MigrationService.h`), created on first use, reset first in `~Engine` | The migration (Spotify API or data export → YouTube Music, no cap) and the opt-in two-way sync |
| `Events::MigrationChanged{MigrationSnapshot}` | The page's state. No secrets |
| `HttpMethod::Put`, `HttpMethod::Delete` (`Net/HttpClient.h`) | Spotify's `PUT/DELETE /me/library` and playlist item removal |
| `LogMigration` category | Method and host only; never tokens or codes |
| Settings `migration.spotify_client_id`, `migration.spotify_port` | The user's own Spotify app and its loopback redirect port |

For `ui/web`: `migrationChanged` would carry the snapshot one to one; commands map to the `MigrationService` methods.

### v16 (2026-11-28: remove another account from Unrecorded, ADR-0220)

Additive. See `docs/engine/AUTH.md` "Removing an account".

| Change | What for |
|---|---|
| `Engine::RemoveAccount(key, done)`, `Engine::RestoreAccount(key, done)` | Sign out of a profile that isn't the active one without switching to it ("Remove" in Settings) and add it back |
| `PlaybackController::Cue(position)`; `queue.json` `"resume"` | The last song shows paused where it was after a restart, without loading anything (ADR-0221) |
| `AccountListEntry::bRemoved` | The list still carries removed accounts (for "Add back"); the engine never switches to or opens them |
| `AccountDirectory::IsRemoved`, `MarkRemoved`, `Restore`, `ClearRemoved`, `GetRemoved`, `SuffixOfKey`; `accounts.json` gains `"removed": [keys]` | Persisting removals as account keys (hashes) only |

### v15 (2026-11-28: Jam server authentication, ADR-0190)

Additive in the snapshot, one changed struct. See `docs/jam/JAM_PROTOCOL.md` "Server authentication" and `docs/jam/JAM_CLIENT_SYNC.md` "Verifying the server".

| Change | What for |
|---|---|
| `JamClientSnapshot::ServerLabel`, `ServerTrust` (`JamServerTrustState`: None, Unverified, Verifying, Verified), `ServerKeyFingerprint`, `bServerChannelBound` | The Jam page's server line. Public data only (a fingerprint of a public key) |
| `JamServerPlan::Servers` (`JamServerTarget{Url, Label, Trust}`) replaces `JamServerPlan::Urls` (now a method, `Urls()`) | Each server carries what it must prove (`JamServerTrust{ServerId, PinnedKeys, bRequireChannelBinding}`, `Jam/JamServerAuth.h`) |
| `JamServers::PlanCreate` / `PlanJoin(choice, url, customKeys = {})`, `TrustFor(builtin)`, `JamBuiltinServer::Keys` | Built-in pins, and `jam.server_key` for a custom server |
| `JamHttpResponse::TlsCertSha256`, `IJamWebSocket::GetTlsCertSha256()` (default "") | Channel binding: the certificate the transport was served |

Behaviour: a pinned server that fails verification ends the attempt with `EndReason` "Couldn't verify the Jam server. It may have moved or been replaced, so nothing was sent." For `ui/web`: the four snapshot fields map one to one in `jamChanged`.

### v14 (UI polish 2026-11-28: cached shelf pages)

One addition, plus one behaviour change. `engine/Public/Cache/PageCache.h` (`CachedShelfPage`, `PageCache`), `engine/Public/Core/ListDiff.h` (used by the Qt models; not part of the command surface); see `docs/ui/QT_UI.md` "Cached pages and animated refreshes", ADR-0180 to ADR-0182.

| Addition | What for |
|---|---|
| `Engine::GetCachedPage(browseId, params = {}) → std::optional<CachedShelfPage>` | Synchronous, memory only: the first page the last successful `Browse` (or `GetCharts`: browseId `FEmusic_charts`, params the country code) returned as this identity, with `SavedAtMs`. UIs render it at once and `Browse` again in the background when it is stale |
| `Models.h`: `CardFromJson`, `ShelfFromJson`, `ShelfPageFromJson` | Type-checked inverses of `ToJson` (the page cache reads its file with them) |

Behaviour: every successful first-page `Browse` and `GetCharts` also stores its page in the identity's `cache/pages<suffix>.json` (bounded, atomic, epoch-checked); the file is read on a worker started by `Create` (a `GetCachedPage` that comes first waits for it, at most 2 s) and on every identity switch, and cleared on sign-in and sign-out. Continuations and search are not cached. For `ui/web`: a JSON-RPC `getCachedPage` maps one to one.

### v13 (1.7.4: default account and stable account keys)

Additions only, plus one behaviour change at startup. `engine/Public/Auth/AccountDirectory.h` (`AccountDirectory`, `AccountDirectoryEntry`, `StartIdentityChoice`); see `docs/engine/AUTH.md` "Default account and stable account keys", ADR-0173 and ADR-0174.

| Addition | What for |
|---|---|
| `AccountListEntry::AccountKey` | 16 hex digits of SHA-256 over the account's Google user id and page id: who the row is, independent of the AuthUser index Google renumbers. Empty if the response had no valid user id. Not a secret, but UIs keep it out of QML anyway |
| `EngineOptions::DefaultAccountKey` | The account to open at every start while it is signed in (`account.default_key`). Invalid values are ignored |
| `Events::DefaultAccountUnavailable` (`OpenedName`) | The default isn't in this session; startup opened `OpenedName` instead (a notice for a toast) |

Behaviour: the startup check now runs on every signed-in start (one accounts-list request; v7 skipped it for the first account) and follows the remembered account by key to its new AuthUser. Per-identity files are named by account key once known (`accounts.json`); `GetListeningDbPath()` returns the database as opened. Sign-in fetches the list once to name the new session's files.


### v12 (UI polish, from branch `ui/visualizer`: audio spectrum for the visualizer)

Additions only. `engine/Public/Audio/SpectrumAnalyzer.h` (`AudioSpectrum`, `SpectrumAnalyzer`), `engine/Public/Audio/AudioTap.h`, `engine/Public/Audio/Fft.h`; see `docs/engine/AUDIO_PIPELINE.md` "Audio tap for the visualizer" and ADR-0160. Written as v8 on its branch (based on v7) and renumbered v12 when it merged on top of v11 (the Jam v8, MCP v9, auto-sync v10, assistant v11).

| Addition | What for |
|---|---|
| `Engine::SetAudioSpectrumEnabled(bool)` | Turns the Player's audio tap on while a visualizer is on screen. Off by default; off costs the audio callback one relaxed atomic load |
| `Engine::GetAudioSpectrum(AudioSpectrum&)` → `bool` | Once per display frame from the UI tick: 32 log-spaced bands, RMS, peak and a beat pulse, smoothed, 0..1. Computed on the caller's thread; a concurrent caller gets the last finished frame (ADR-0234). Returns `bLive`; `bPcmAvailable` is false on the WebView2 fallback |
| `PlaybackController::IsNativeLive()` | Whether the native Player (its clock and tap) belongs to the track on screen |
| `Player::GetAudioTap()` | The tap itself (engine-internal users, tests) |


### v11 (Phase 13 assistant branch: built-in assistant and Liner Notes)

Additions only. `engine/Public/Assistant/*` and `engine/Public/LinerNotes/LinerNotes.h`; see `docs/ai/AI_AND_MCP.md` §3 and §4, ADR-0121 to ADR-0126. The MCP branch's additions (listed under "MCP branch" below) are numbered when it merges.

| Addition | What for |
|---|---|
| `Engine::Assistant()` → `AssistantService` | Settings (`GetState`, `SetEnabled`, `SetLocalOnly`, `SelectProvider`, `SetProviderEndpoint`, `SetSpendCaps`), keys (`SaveKey`, `RemoveKey`; no getter: a key never leaves the engine), per-provider consent (`GetDisclosure`, `SetConsent`), the conversation (`Send`, `Cancel`, `ResetConversation`) and `Narrate`. Runs on its own one-thread pool and HttpClient |
| `AssistantState`, `AssistantProviderView`, `AssistantTurnEvent`, `AssistantTurnOutcome` | What the panel shows; no secrets |
| `SafeMarkdown::Render` (`SafeRendering`) | Model text to an escaped StyledText subset plus a `link:N` table (only allowlisted https hosts). The UI must render with `Text.StyledText` from this, never the raw text |
| `Engine::GetLinerNotes(year, done)` (`LinerNotesStory`) | The year's story cards from StatsService, computed locally (no network) |
| `Engine::NarrateLinerNotes(year, done)` | Optional AI paragraph through the assistant (same consent and caps); plain text |


### v10 (`feat/auto-sync`: automatic library sync and mutation consistency)

Additions only, plus one behaviour change (`SyncLibrary` is coalesced). Based on v7; mainline is v7, to reconcile on merge. See `docs/engine/LIBRARY_AND_SEARCH.md` "Sync triggers", ADR-0170 to ADR-0172.

| Addition | What for |
|---|---|
| `SyncTrigger` (`engine/Public/Library/LibrarySyncScheduler.h`), `ToString`, `IsUserFacing` | Why a sync runs: Manual, SignIn, AccountSwitch, FirstStart, Startup, Periodic, FocusRegained |
| `Events::LibrarySyncProgress::Trigger` | UIs show automatic syncs quietly and toast failures only for user-facing ones |
| `EngineOptions::LibrarySyncIntervalMinutes`, `Engine::SetLibrarySyncInterval(minutes)` | The periodic sync (`library.sync_interval_minutes`, default 60, 0 = manual) now lives in the engine |
| `Engine::SetAppActive(bool)` | The window went to the background or came back; back after 5+ minutes away syncs (debounced, gapped) |
| `Engine::IsLibrarySyncing()` | Initial state for a sync indicator created mid-sync |
| `Engine::RatePlaylist(id, rating, done, albumBrowseId)` | Save or remove an album (its `OLAK5uy_` audio playlist) or a playlist; the library follows |
| `LibraryCacheManager::Update`, `LibraryEdits`, `SyncService::RefreshTarget`, `LibraryTarget`, `ILibrarySource::GetPlaylistHead` | Engine internals behind the mutation consistency (not needed by UIs) |

Behaviour: `SyncLibrary(done)` joins a running sync or the waiting one instead of starting a second; signed out it ends at once with `NotSignedIn` (and a finished event). Every mutation (`EditPlaylist`, `CreatePlaylist`, `DeletePlaylist`, `RateTrack`, `RatePlaylist`, `SetSubscribed`) now publishes `LibraryUpdated` with the local edit before its completion runs, and again if the debounced refresh finds the server disagrees.


### v9 (Phase 13 MCP branch: MCP and listening stats)

Additions only, on top of v8 (the Jam client). **Reconcile note:** numbered after the assistant branch's v6, the accounts branch's v7 and the Jam client's v8; renumber at the final merge if another branch took v9.

| Addition | What for |
|---|---|
| `Engine::Music()` | Blocking `MusicApi&` for in-engine services on TaskPool workers with their own stop tokens (the MCP tool host, so `notifications/cancelled` aborts the InnerTube request). Still behind the account RateLimiter. Not for UI adapters |
| `Engine::GetListeningDbPath()` | Where `listening.db` is, for `StatsService`'s own read-only connection |
| `PlaybackController::SetReportAiPlays(bool)` | "AI sessions don't train my recommendations" (M12): off by default, plays of `ai:*` queue items send no playback/watchtime pings (native path; the WebView2 fallback reports for itself) |
| `QueueModel::InsertUpcoming(tracks, offset, source, expectedRevision)`, `ReplaceUpcoming(...)`, `RemoveItems(ids)` | Revision-checked, atomic AI writes and their undo (M3). `RemoveItems` never removes the playing item |
| `engine/Public/Stats/StatsService.h` | Local stats (13.1): summary, top artists/tracks, discovery, streaks, personality, known ids |
| `engine/Public/Mcp/*` | `ToolRegistry`, `ConsentGate`, `McpSession`, `MusicToolset` + `IMusicToolHost`/`EngineToolHost`, `AiActivityLog`, `OutputSanitizer`, `McpPipeServer`, `McpPairingStore`, `McpService`, `McpClientConfig` (see `docs/ai/AI_AND_MCP.md`) |

### v8 (Phase 10, the Jam client)

Additions only, plus three additive playback members. Types: `engine/Public/Jam/` (`JamTypes.h`, `JamClient.h`, `JamFollower.h`); behaviour: `docs/jam/JAM_CLIENT_SYNC.md`. 

```mermaid
flowchart LR
    UI["JamBridge (QML Jam)"] -->|"Create / Join / Leave,<br/>AddToQueue, Chat, React,<br/>host: Play/Pause/Seek/Skip,<br/>Kick, TransferHost, RotateJoinLink"| JC["Engine::Jam()<br/>JamClient (own thread)"]
    JC -->|"JamChanged, JamChat,<br/>JamReactions, JamNoticeRaised"| UI
    JC --> EJP["EngineJamPlayer"] -->|"LoadCurrent, SetPaused,<br/>SetPlaybackRate, Seek"| PC["PlaybackController"]
```

| Addition | What for |
|---|---|
| `Engine::Jam()` → `JamClient&` | The Jam client, created on first use (loads or creates the DPAPI-protected `jam-key.bin`). All commands queue and return at once |
| `Engine::JamAddTrack(const Track&)` | "Add to Jam" from any track menu (converts to the protocol's track) |
| `Events::JamChanged`, `JamChat`, `JamReactions`, `JamNoticeRaised` | See the event table |
| `PlaybackController::LoadCurrent(start, bStartPaused)` | Load the queue's current item at a position, optionally parked for a scheduled start; never skips an unplayable item (the room decides) |
| `PlaybackController::SetPaused(bool)` | Idempotent pause/resume (scheduled starts) |
| `PlaybackController::SetPlaybackRate(double)` / `GetPlaybackRate()` | Drift correction on the native backend (clamped 0.9 to 1.1; the Jam uses ±2%), kept across loads |
| `PlaybackController::SetAutoAdvance(bool)` | Off during a Jam: a track that ends doesn't advance the local queue |
| `PlaybackController::SupportsRateControl()` | False on the fallback backend (hard-seek-only, 10.6.7) |
| `IPlaybackBackend::SetPlaybackRate(double)` (default no-op), `NativeBackend` override | Rate reaches the Player's resampler (4.7) |


### v7 (Phase 1 accounts branch: AuthUser and brand account switching)

Additions only. `engine/Public/Auth/AccountIdentity.h`, `AccountListEntry` in `engine/Public/InnerTube/AccountManager.h`; see `docs/engine/AUTH.md` "Accounts and brand accounts", ADR-0130 and ADR-0131.

| Addition | What for |
|---|---|
| `AccountIdentity` (`AuthUser`, `PageId`, `Make`, `IsDefault`, `IsBrand`, `StorageSuffix`) | Which identity requests act as. Only `Make()` builds a valid one (AuthUser 0..9, page id of 10 to 32 digits) |
| `Engine::GetIdentity()` | The active identity |
| `Engine::ListAccounts(done)` | The session's Google and brand accounts (`AccountListEntry`: identity, name, handle, byline, avatar, selected, has channel, disabled). One request, two if the web endpoint fails; NotSignedIn without a session |
| `Engine::SwitchIdentity(identity, done)` | Re-checks the list, then swaps the queue, library and listening history to the identity's own files and re-reads the account. NotFound if it is no longer listed |
| `Events::IdentityChanged` (`Identity`, `bDegraded`, `Reason`) | After a switch, a sign-in/sign-out reset, or a fallback because the stored identity is gone (toast `Reason`). UIs rebuild their pages and persist the choice |
| `EngineOptions::AuthUser`, `EngineOptions::PageId` | The identity to start as (`account.auth_user`, `account.page_id` in settings.json) |

### v6 (Phase 13 assistant branch: history import)

Additions only. `engine/Public/History/HistoryBackfill.h`; see `docs/ai/AI_AND_MCP.md` §1 "Backfill" and ADR-0120.

| Addition | What for |
|---|---|
| `HistoryImportStatus`, `Engine::GetHistoryImportStatus(done)` | Where the one-time YouTube Music history import stands (state, pages, rows, page cap hit, finished at). No continuation token crosses the API |
| `Engine::ImportYouTubeHistory(done)` | Starts (or resumes) the import. User-triggered only; NotSignedIn without a session, InvalidState once done or while running |
| `Engine::GetImportedHistory(limit, done)`, `Engine::DeleteImportedHistory(done)` | The imported rows (`ImportedHistoryEntry`: id, title, artists, album, section label, order) and their deletion. `ClearListeningHistory` deletes them too |

### v5 (Phase 9, update check)

Additions only. `engine/Public/Update/UpdateChecker.h` (`SemVer`, `UpdateInfo`, `UpdateCheckResult`, `UpdateChecker`); see `docs/PLATFORM_WINDOWS.md` "Update check" and ADR-0081.

| Addition | What for |
|---|---|
| `Engine::CheckForUpdate(bForce, Completion<UpdateCheckResult>)` | Asks GitHub Releases (pinned URL, notify only). `bForce = false` is skipped (`bSkippedRecentlyChecked`) if the last check was under 24 h ago; `Update` is set when a newer release exists. Nothing is downloaded |
| `BuildVersion`, `GitRevision`, `VersionMajor/Minor/Patch`, `ProductName` in `Version.h` | Version stamping (ADR-0083): `BuildVersion` is `x.y.z-dev+<sha>` outside release builds |
| `Paths::MigrateLegacyFolder`, `Paths::GetMigrationReport`, `Paths::Migration` | The `ytm-desktop` to `Unrecorded` data-folder move (ADR-0082); `Initialise` runs it |

### v4 (Phase 8, synced lyrics)

Additions only. The lyrics types live in `engine/Public/Lyrics/Lyrics.h` (`Document`, `Line`, `Word`, `Cursor`, `Locate`); see `docs/engine/LYRICS.md`.

| Addition | What for |
|---|---|
| `Engine::GetSyncedLyrics(videoId, Completion<std::optional<Lyrics::Document>>)` | The best lyrics: cache, else one `next` plus YTM timed → LRCLIB → YTM plain (rate-limited). nullopt = no provider has any (remembered a day); an error = every provider failed (not cached). `OffsetMs` carries the stored nudge |
| `Engine::SetLyricsOffset(videoId, offsetMs)` | Persist the user's nudge (50 ms steps, ±10 s, positive = lyrics later) on a worker. The UI also sets `Document::OffsetMs` on the copy it holds |
| `Engine::SetLrclibEnabled(bool)` + `EngineOptions::bLyricsLrclib` | The `lyrics.lrclib` setting (default on). Off: nothing is sent to lrclib.net |
| `Engine::GetPlaybackPosition()` → `PlaybackController::GetLivePosition()` | Lock-free position from the native Player's sample clock (atomics), cheap enough for every display frame; the last published position on the fallback or while loading. The ~1 Hz snapshot tick is unchanged |
| `MusicApi::GetTimedLyrics(browseId, durationMs)`, `ClientProfiles::AndroidMusic()` | Timed lyrics as the ANDROID_MUSIC client, no cookies (ADR-0041) |
| `HttpRequest::bFollowRedirects` | Per-request redirect switch (off for host-pinned LRCLIB) |

### v3

Additions only (no signature changes), for the settings page and error UX (plan 7.12, 7.14):
- `EngineOptions`: `OutputDeviceId`, `bNormalizeLoudness`, `CrossfadeSeconds`.
- `AudioCacheInfo` + `Engine::GetAudioCacheInfo`, `SetAudioCacheLimit`, `ClearAudioCache`, `SetDownloaded`, `IsDownloaded`, `SetLoudnessNormalization`, `SetCrossfadeSeconds`.
- `PlaybackSnapshot`: `LastErrorCode`, `LastErrorVideoId`, `UnavailableVideoIds` (tracks refused as Unplayable/RegionRestricted this session, capped at 256; skipped tracks never surface as `LastError`, so this is how the UI learns of them).
- `Logger::GetCategoryLevel` (the per-category log level picker).
- History page (plan 7.10): `Engine::GetListeningHistory(limit, done)` (local `listening.db`, newest first, empty when history is unavailable), `DeleteHistoryPlay(instanceId, done)` and `ClearListeningHistory(done)` (the residue-free HistoryRecorder deletes, run on the pool). `PlayRecord` gains `Artists`, `AlbumId`, `AlbumName`, `DurationMs`, `bExplicit`.

| Version | Date | Change |
|---|---|---|
| v24 | 2027-01-01 | Downloads that resume (ADR-0354 to ADR-0356): `QueueDownloads`, `GetDownloadItem(s)`, `GetDownloadSummary`, `RetryDownloads`, `CancelDownloads`, `RemoveAllDownloads`, `SetDownloadsSuspended`, `DownloadItemChanged`, `bBackgroundSync` |
| v23 | 2027-01-01 | The Android media service (ADR-0330 to ADR-0332): `EngineOptions::OutputGate`, `PlaybackController::SetDuckGain`/`GetDuckGain`, `PlaybackSessionState` |
| v22 | 2026-12-31 | The network policy and the sleep timer (ADR-0342 to ADR-0346): `SetNetworkPolicy`, `NetworkPolicyChanged`, `AudioQuality::High`, `SetSleepTimer`/`SetSleepTimerEndOfTrack`/`CancelSleepTimer`, `SleepTimerChanged` |
| v21 | 2026-12-30 | The platform host (ADR-0251): `Create(Options, IAndroidHost)`, `IsOnline` |
| v20 | 2026-12-28 | Gapless and crossfade wired to the queue (ADR-0247): `EngineOptions::bGapless`, `Engine::SetGapless`; crossfade/gapless now take effect on the native player |
| v19 | 2026-11-28 | Albums and artists on disk (ADR-0211): `GetCachedAlbum`, `GetCachedArtist`, `AlbumFromJson`, `ArtistFromJson`; `GetAlbum`/`GetArtist` store what they return |
| v18 | 2026-11-28 | Unrecorded Connect (ADR-0200 to ADR-0205): `Connect()`, `ConnectChanged`/`ConnectNoticeRaised`/`ConnectVolumeRequested`, `PlaybackController::SetFadeGain`/`DropCue`, X25519, HKDF, QR |
| v17 | 2026-11-28 | Spotify migration and two-way sync (ADR-0191 to ADR-0195): `Migration()`, `Events::MigrationChanged`, `HttpMethod::Put/Delete` |
| v16 | 2026-11-28 | Remove another account from Unrecorded (ADR-0220): `RemoveAccount`, `RestoreAccount`, `AccountListEntry::bRemoved`, `"removed"` in accounts.json |
| v15 | 2026-11-28 | Jam server authentication (ADR-0190): server-trust fields in `JamClientSnapshot`, `JamServerPlan::Servers` with per-server `JamServerTrust`, TLS certificate hashes from the transport |
| v13 | 2026-11-27 | Default account and stable account keys (ADR-0173, ADR-0174): `AccountListEntry::AccountKey`, `EngineOptions::DefaultAccountKey`, `Events::DefaultAccountUnavailable`, `Auth/AccountDirectory.h`; startup resolves the identity with one accounts-list request |
| v12 | 2026-11-27 | Audio spectrum for the visualizer (ADR-0160): `SetAudioSpectrumEnabled`, `GetAudioSpectrum`, `AudioSpectrum` (`Audio/SpectrumAnalyzer.h`), `PlaybackController::IsNativeLive`. Was v8 on the visualizer branch (based on v7); renumbered on top of v11 when it merged |
| v11 | 2026-11-27 | Built-in assistant (`Assistant()`) and Liner Notes (`GetLinerNotes`, `NarrateLinerNotes`). On top of mainline v9 (MCP); reconcile with other branches on merge |
| v10 | 2026-11-27 | Automatic library sync and mutation consistency: `SyncTrigger`, `LibrarySyncProgress::Trigger`, `SetAppActive`, `SetLibrarySyncInterval`, `IsLibrarySyncing`, `RatePlaylist`, `EngineOptions::LibrarySyncIntervalMinutes`; `SyncLibrary` coalesces. Based on v7; to reconcile on merge |
| v9 (MCP branch) | 2026-11-27 | MCP and stats (Phase 13): `Music()`, `GetListeningDbPath()`, `SetReportAiPlays`, revision-checked queue writes, `Stats/` and `Mcp/` headers. Numbered after the Jam client's v8 |
| v8 | 2026-11-27 | The Jam client: `Engine::Jam()`, `JamAddTrack`, the four `Jam*` events; `PlaybackController::LoadCurrent`, `SetPaused`, `SetPlaybackRate`, `SetAutoAdvance`, `SupportsRateControl`; `IPlaybackBackend::SetPlaybackRate` |
| v7 (accounts branch) | 2026-11-27 | Account switching: `GetIdentity`, `ListAccounts`, `SwitchIdentity`, `Events::IdentityChanged`, `EngineOptions::AuthUser/PageId`. Based on v6; to reconcile with the MCP branch's bump on merge |
| v6 (assistant branch) | 2026-11-26 | One-time YouTube Music history import (`ImportYouTubeHistory`, `GetHistoryImportStatus`, `GetImportedHistory`, `DeleteImportedHistory`). Parallel with the MCP branch's bump: to reconcile on merge |
| v5 | 2026-11-26 | Update check (`CheckForUpdate`), version stamping, data-folder migration |
| v4 | 2026-11-26 | Synced lyrics: `GetSyncedLyrics`, `SetLyricsOffset`, `SetLrclibEnabled`, `GetPlaybackPosition`, `EngineOptions::bLyricsLrclib`; `SetSubscribed` takes the optional subscribe-button `Params` (source compatible) |
| v3 | 2026-11-26 | Settings/error UX and the Phase 7 pages, see above |
| v2 | 2026-11-26 | `Browse(browseId, params, done)` overload; `Card::BrowseParams` (mood/genre pages). Fixes the parser leaking params into `Card::Subtitle` |
| v1 | 2026-11-26 | Initial freeze: Engine facade (account, browse, search, library, playback, queue, mutations, plain lyrics, thumbnails) and the events above |

#### v3 additions for the pages (plan 7.4, 7.5, 7.7, 7.8)

Also additions only. `IsDownloaded` is shared with the settings additions above; batch downloads from a playlist go through `DownloadTracks`.

```mermaid
flowchart LR
    UI["Playlist / album page<br/>Download"] -->|"DownloadTracks(ids)"| OD["OfflineDownloader<br/>one worker, one track at a time"]
    OD -->|"already cached"| PIN["AudioCacheManager::SetPinned"]
    OD -->|"DownloadStream (signed in only)"| ST["Store + SetPinned"]
    OD -->|"Events::DownloadProgressChanged"| BUS["EventBus"] --> UI
```

| Addition | What for |
|---|---|
| `GetCharts(countryCode, done)` | Charts for a country (`formData.selectedValues`); `"ZZ"` = global. Codes are validated (two upper-case letters) |
| `PlayWatchPlaylist(playlistId, videoId, done)` | Playlist radio (`RDAMPL` + id), an artist's Shuffle (`Artist::ShuffleId`) and Mix (`Artist::RadioId`). `MusicApi::GetWatchNext` now omits an empty `videoId` |
| `DownloadTracks(ids)`, `RemoveDownloads(ids, done)`, `IsDownloadPending(id)` | Offline downloads through `OfflineDownloader` (`engine/Public/Cache/OfflineDownloader.h`): sequential, pins tracks that are already cached instead of re-fetching, needs a signed-in session (ADR-0017). Unpinning keeps the file as evictable cache |
| `Events::DownloadProgressChanged{DownloadProgress}` | Done / total / failed per batch, `bFinished` when the queue drains |
| `AudioCacheManager::IsPinned(id)` | Fast pinned check for row badges |
| `Shelf::MoreBrowseParams` | "See all" on artist shelves needs browse params (discography `MPAD…`, live performances) |
| `Playlist::AuthorId`, `Year`, `DurationLabel` | Playlist header; editorial playlists name their curator in a facepile, which is now read when `straplineTextOne` is missing |
| `Album::MoreShelves` | Carousels under the track list ("Releases for you", other versions) |
| `Artist::MonthlyListenersText` | "635M monthly audience" in the artist header |
| `ShelfPage::Countries`, `ShelfPage::Country` | Charts country picker: option names paired with their ISO codes from `frameworkUpdates` mutations; the selected one |

#### v3 additions for full playlists (plan 7.7, ADR-0037)

Additions only. `GetPlaylist` keeps following every continuation in one call (the CLI and the library sync use it); the page fetches batch by batch so it can show the first one at once.

| Addition | What for |
|---|---|
| `GetPlaylistFirstPage(playlistId, done)` | Header and the first batch (about 100 tracks) in one request, `ContinuationToken` set when there are more |
| `GetPlaylistContinuation(token, done)` | The next batch: only `Tracks` and `ContinuationToken` are set (empty = last). One rate-limited request; callers chain them sequentially |
| `QueueModel::ExtendContext(type, contextId, tracks)` | Adds later batches to a queue started early from the same playlist; refuses (false) once the context changed. Unshuffled after the last context item, shuffled scattered among the upcoming items |
| `MusicApi::GetPlaylistFirstPage` / `GetPlaylistContinuation` | The same, synchronous |

#### v3 additions for the player UI (plan 7.1, 7.2, 7.3)

Additions only. The output device id is the same one `EngineOptions::OutputDeviceId` takes at startup; the settings key `playback.output_device` now applies live through `SetOutputDevice`.

| Addition | What for |
|---|---|
| `Engine::ListOutputDevices(done)` | Device enumeration on a worker (WASAPI does COM calls) |
| `Engine::SetOutputDevice(id)` → `PlaybackController::SetOutputDevice` → `IPlaybackBackend::SetOutputDevice` → `Player::SetOutputDevice` | Switch the output mid-track: the device is reopened with the same format, the ring, decoder and clock are untouched. Empty id = system default (follows Windows). The fallback ignores it |
| `PlaybackSnapshot::BufferedRanges` + `IPlaybackBackend::GetBufferedRanges()` | Seek bar buffered indicator: merged `[start, end)` fractions of the track. Native maps the `RangeFetcher`'s fetched byte ranges linearly; cached plays report `[0, 1]`; the fallback reports nothing |
| `Engine::GetRelated(videoId, done)` | Now Playing "Related": watch-next's related browse id, then that shelf page (two rate-limited requests; an empty page if the track has none) |
| `Engine::CreatePlaylist(title, description, privacy, videoIds, done)` | "Save queue as playlist" in one request (MusicApi already took the ids) |

The fallback backend now applies the same cubic volume curve as the native Player, so the slider sounds the same on both.

## Open questions / to fill in during implementation

- ~~Futures vs. callbacks vs. request ids~~: callbacks (`Completion<T>`), see Rules.
- ~~Continuations~~: opaque tokens (`ShelfPage` carries the token; `BrowseContinuation(token)`).
- ~~Versioning~~: an integer API level, `EngineApiVersion`, bumped on any header change and logged here.
- Code generator for the TypeScript client (own tool vs. schema-driven): decide in 12.2.3.
