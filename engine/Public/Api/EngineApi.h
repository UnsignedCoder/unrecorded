#pragma once
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "engine/Public/Api/Events.h"
#include "engine/Public/Assistant/AssistantService.h"
#include "engine/Public/LinerNotes/LinerNotes.h"
#include "engine/Public/Audio/SpectrumAnalyzer.h"
#include "engine/Public/Cache/AudioCacheManager.h"
#include "engine/Public/Cache/OfflineDownloader.h"
#include "engine/Public/Core/EventBus.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/History/HistoryRecorder.h"
#include "engine/Public/InnerTube/MusicApi.h"
#include "engine/Public/Connect/ConnectClient.h"
#include "engine/Public/Jam/JamClient.h"
#include "engine/Public/Migration/MigrationService.h"
#include "engine/Public/InnerTube/Parsers/Pages.h"
#include "engine/Public/Library/SearchEngine.h"
#include "engine/Public/Lyrics/Lyrics.h"
#include "engine/Public/Model/Models.h"
#include "engine/Public/Cache/DetailPageCache.h"
#include "engine/Public/Cache/PageCache.h"
#include "engine/Public/Playback/PlaybackController.h"
#include "engine/Public/Queue/QueueModel.h"
#include "engine/Public/Stream/StreamResolver.h"
#include "engine/Public/Update/UpdateChecker.h"

namespace unsignedhx {
    class ThumbnailCache;
    class IAndroidHost;

    /** @brief Engine API level. Bumped on every change to this header or Events.h (ENGINE_API.md changelog). */
    inline constexpr int EngineApiVersion = 24;

    /** @brief Completion of an async command. Runs on an engine worker thread, never the caller's. */
    template <typename T>
    using Completion = std::function<void(Result<T>)>;

    /** @brief A local library search result, by value (safe to keep across library syncs). */
    struct LibraryHit {
        /** The matching track. */
        Track Song;
        /** Playlist it was found in ("LM" = liked songs). */
        std::string PlaylistId;
        /** Index in that playlist ("play from here"). */
        int Position = 0;
        /** Relevance (higher first). */
        double Score = 0.0;
    };

    /** @brief How the engine starts. Defaults are what the app uses. */
    struct EngineOptions {
        /** Audio quality for native playback (v22: on Wi-Fi / unmetered networks; the desktop is always unmetered). */
        AudioQuality Quality = AudioQuality::Auto;
        /** v22: streaming quality on mobile data (`network.mobile_quality`, ADR-0342). SetNetworkPolicy() changes it live. */
        AudioQuality MeteredQuality = AudioQuality::Normal;
        /** v22: prefetch the next tracks on mobile data too (`network.mobile_prefetch`). Off under Data Saver regardless. */
        bool bMeteredPrefetch = false;
        /** v22: offline downloads only on Wi-Fi (`downloads.wifi_only`); on mobile data the queue waits. */
        bool bDownloadsUnmeteredOnly = true;
        /** v22: offline download quality (`downloads.quality`); nullopt = Auto (what the desktop always did). */
        std::optional<AudioQuality> DownloadQuality;
        /**
         * v24: downloads don't run until SetDownloadsSuspended(false). Android starts this way:
         * there, downloads run only while a transfer job or a foreground service does (ADR-0355).
         */
        bool bDownloadsSuspended = false;
        /** v24, tests and debug fixtures only: opens downloads instead of YouTube (no session needed). */
        OfflineDownloader::OpenFn DownloadOpener;
        /** No audio device (tests, CI). */
        bool bNullAudio = false;
        /** WASAPI exclusive mode (4.3.4). */
        bool bExclusiveAudio = false;
        /** Audio cache size cap. */
        std::uint64_t AudioCacheBytes = 2ull * 1024 * 1024 * 1024;
        /** Run the stream canary at startup (3.7). Off in tests. */
        bool bRunCanary = true;
        /** Allow the WebView2 fallback player (off in headless tests). */
        bool bAllowFallback = true;
        /** v3: output device id from ListOutputDevices() (empty = system default). */
        std::string OutputDeviceId;
        /** v3: apply YouTube's per-track loudness gain (4.6). SetLoudnessNormalization() changes it live. */
        bool bNormalizeLoudness = true;
        /** v3: crossfade length, 0..12 s (4.5). SetCrossfadeSeconds() changes it live. Native player only, off during a Jam (ADR-0247). */
        int CrossfadeSeconds = 0;
        /** v20: gapless playback (`playback.gapless`, ADR-0247). SetGapless() changes it live. Native player only, off during a Jam. */
        bool bGapless = true;
        /** v4: ask LRCLIB for lyrics (`lyrics.lrclib`; sends title/artist/album/duration to lrclib.net). SetLrclibEnabled() changes it live. */
        bool bLyricsLrclib = true;
        /**
         * v7: the identity to start as (`account.auth_user`, `account.page_id` in settings.json):
         * a Google account index of the session and an optional brand page id. Invalid values
         * start the default identity; a brand account the user lost access to falls back to its
         * Google account at startup (Events::IdentityChanged with bDegraded).
         */
        int AuthUser = 0;
        /** v7: brand account page id (digits) or empty. See AuthUser. */
        std::string PageId;
        /**
         * v13: the account to start as whenever it is signed in to the session
         * (`account.default_key` in settings.json): an AccountListEntry::AccountKey, 16 lower-case
         * hex digits, or empty for none. It beats AuthUser/PageId; if it isn't in the session the
         * remembered identity opens and Events::DefaultAccountUnavailable says so. Invalid values
         * are ignored.
         */
        std::string DefaultAccountKey;
        /**
         * v8: minutes between background library syncs (`library.sync_interval_minutes`); 0 =
         * manual only, which also turns off the focus and stale-startup syncs. Sign-in, account
         * switch and a missing library always sync. SetLibrarySyncInterval() changes it live.
         */
        int LibrarySyncIntervalMinutes = 60;
        /**
         * v23: asked right before the native player opens or restarts its audio output
         * (PlayerOptions::OutputGate); false keeps it closed. Android passes EngineHost's
         * foreground-service gate (ADR-0331). Null (the desktop) = always allowed.
         */
        std::function<bool()> OutputGate;
    };

    /** @brief The one-time history import as the UI sees it (v6). The continuation token stays in the engine. */
    struct HistoryImportStatus {
        /** Not started, in progress (interrupted) or done. */
        BackfillState State = BackfillState::NotStarted;
        /** Pages fetched. */
        int Pages = 0;
        /** Rows imported. */
        int Rows = 0;
        /** Stopped at the page cap (older history was not imported). */
        bool bHitPageCap = false;
        /** When it finished, Unix seconds (0 until done). */
        std::int64_t FinishedAtUtc = 0;
        /** An import is running right now. */
        bool bRunning = false;
    };

    /** @brief The audio cache as the settings page shows it (v3). No file names or keys. */
    struct AudioCacheInfo {
        /** Cache folder (UTF-8), shown read-only. */
        std::string Directory;
        /** Plaintext bytes of every cached track, downloads included. */
        std::uint64_t TotalBytes = 0;
        /** Plaintext bytes of the downloads (pinned), which the size limit leaves out (ADR-0240). */
        std::uint64_t PinnedBytes = 0;
        /** Tracks in the cache. */
        std::size_t TrackCount = 0;
        /** Offline downloads (pinned rows), most recent first. */
        std::vector<CacheEntry> Downloads;
        /** False if the cache failed to open (the rest is empty). */
        bool bAvailable = false;
    };

    /**
     * @brief The one object a UI talks to (Engine API v1, plan 6.1).
     *
     * The contract has no Qt types, so the Qt bridge and the `ui/web` JSON-RPC bridge drive the
     * same engine.
     * - **Commands** return immediately. Network work runs on the engine's TaskPool and finishes
     *   through a Completion, called on a worker thread.
     * - **State** arrives as events on Events() (Events.h).
     * - **Playback** commands go through Playback() (already non-blocking). The queue is
     *   Queue() (thread-safe).
     * - **Secrets never cross this boundary:** no cookies, tokens or stream URLs are handed out
     *   (CONTRIBUTING.md rule 5).
     *
     * Startup, on a worker: load the stored session, warm-start the library from disk, resolve the
     * identity against the accounts list (v13: the default account, else the remembered one
     * followed by its account key), read the account, then choose the backend (ChooseBackend,
     * plus the canary when native is possible).
     *
     * @see docs/ENGINE_API.md
     */
    class Engine {
    public:
        /**
         * @brief Builds the engine (fast; network work starts in the background).
         * @param Host v21: the platform services on Android (IAndroidHost.h, ADR-0251); null on the
         *        desktop. With a host, online/offline follows the host's network callback instead
         *        of polling. The engine keeps it until destroyed and clears its listener first.
         */
        static Result<std::unique_ptr<Engine>> Create(const EngineOptions& Options = {}, std::shared_ptr<IAndroidHost> Host = nullptr);
        ~Engine();

        Engine(const Engine&) = delete;
        Engine& operator=(const Engine&) = delete;

        /** @brief Event bus for everything in Events.h. */
        EventBus& Events();
        /** @brief v21: online as the network monitor sees it now (Events::NetworkChanged reports changes). */
        bool IsOnline() const;

        // --- Account ---
        /** @brief True if a session is loaded. */
        bool IsSignedIn() const;
        /** @brief The account as last read (empty until fetched). */
        std::optional<AccountInfo> GetAccount() const;
        /**
         * @brief Opens the Google sign-in window (its own thread and message loop) and stores the session.
         * @param bAddAccount Google's add-account page (1.7.3): another account joins the session.
         */
        void SignIn(Completion<AccountInfo> Done, bool bAddAccount = false);
        /** @brief Deletes the stored session and login profile. */
        void SignOut(Completion<void> Done);
        /** @brief Current native/fallback decision. */
        BackendDecision GetBackendDecision() const;

        // --- Accounts and brand accounts (v7, plan 1.7.3) ---
        /** @brief The identity requests act as now (AuthUser index + brand page id; not secrets). */
        AccountIdentity GetIdentity() const;
        /**
         * @brief The session's Google accounts and brand accounts (one rate-limited request,
         *        two if the web endpoint fails), with the active one marked bSelected.
         * @param Done NotSignedIn without a session.
         */
        void ListAccounts(Completion<std::vector<AccountListEntry>> Done);
        /**
         * @brief Acts as another identity from now on.
         *
         * Re-checks the accounts list first (the target must still be listed and enabled), then:
         * stops playback, flushes pending playback reports, saves the queue and loads the target's
         * own queue, library (`metadata-<key>.json`) and listening history (`listening-<key>.db`);
         * the audio, thumbnail and lyrics caches stay shared. Re-reads the account and the
         * backend decision (Premium can differ) and publishes Events::IdentityChanged. The app
         * persists the choice in settings.json.
         * @param Done The new account; NotFound if the target is no longer in the session's list,
         *        NotSignedIn without a session, InvalidArgument for an invalid identity.
         */
        void SwitchIdentity(const AccountIdentity& Target, Completion<AccountInfo> Done);
        /**
         * @brief v16: removes an account that isn't the active one from Unrecorded ("sign out of
         *        another profile"). Google offers no per-account sign-out on the web, so the account
         *        stays in the browser session; Unrecorded marks its key removed in accounts.json,
         *        never switches to it or opens it at start, and deletes its files on this PC
         *        (library copy, queue, listening history, page cache). Shared caches stay.
         * @param Key The account's stable key (AccountListEntry::AccountKey).
         * @param Done InvalidArgument for an invalid key, InvalidState for the active account
         *        (sign out instead), NotSignedIn without a session.
         */
        void RemoveAccount(const std::string& Key, Completion<void> Done);
        /** @brief v16: "Add back": takes a removed account off the list (its library syncs again when opened). */
        void RestoreAccount(const std::string& Key, Completion<void> Done);

        // --- Browse ---
        /** @brief Any shelf page by browse id (Pages::BrowseIds: home, explore, charts, moods, library, history). */
        void Browse(const std::string& BrowseId, Completion<ShelfPage> Done);
        /** @brief A browse that needs params (mood/genre pages: `Card::BrowseParams`). v2. */
        void Browse(const std::string& BrowseId, const std::string& Params, Completion<ShelfPage> Done);
        /**
         * @brief The page a Browse (or GetCharts) last returned for these arguments, from the
         *        identity's page cache (memory; read from disk at startup and on a switch). v14.
         *
         * For stale-while-revalidate pages: show this at once, then Browse again in the
         * background. Every successful first-page Browse/GetCharts updates it; continuation
         * pages are not cached. Charts: BrowseId "FEmusic_charts", Params = the country code.
         * @return The page and when it was fetched, or nullopt if it was never fetched as this identity.
         */
        std::optional<CachedShelfPage> GetCachedPage(const std::string& BrowseId, const std::string& Params = {}) const;
        /** @brief Next page of a shelf page (opaque token from ShelfPage). */
        void BrowseContinuation(const std::string& ContinuationToken, Completion<ShelfPage> Done);
        void GetPlaylist(const std::string& PlaylistId, Completion<Playlist> Done);
        /**
         * @brief Header and the first batch of tracks (about 100) in one request, with
         *        `ContinuationToken` set when there are more. v3 (plan 7.7: full playlists).
         */
        void GetPlaylistFirstPage(const std::string& PlaylistId, Completion<Playlist> Done);
        /**
         * @brief The next batch of a playlist's tracks (only `Tracks` and `ContinuationToken`
         *        are set; an empty token means it was the last batch). One rate-limited request:
         *        callers chain them one after another, never in parallel. v3.
         */
        void GetPlaylistContinuation(const std::string& ContinuationToken, Completion<Playlist> Done);
        /** @brief An album page (every track, the shelves under it). v19: a success is also kept in the detail page cache. */
        void GetAlbum(const std::string& BrowseId, Completion<Album> Done);
        /** @brief An artist page (header and shelves). v19: a success is also kept in the detail page cache. */
        void GetArtist(const std::string& ChannelId, Completion<Artist> Done);
        /**
         * @brief The album GetAlbum last returned for BrowseId as this identity, from the detail
         *        page cache (memory; read from disk at startup and on a switch). v19, ADR-0211.
         *
         * Stale-while-revalidate like GetCachedPage: show it at once, then GetAlbum again in the
         * background when it is old. Never touches the network; waits for the startup load at most 2 s.
         * @return The album and when it was fetched, or nullopt.
         */
        std::optional<CachedAlbum> GetCachedAlbum(const std::string& BrowseId) const;
        /**
         * @brief The artist GetArtist last returned for ChannelId as this identity (a subscribe made
         *        since is patched in). v19, ADR-0211.
         * @return The artist and when it was fetched, or nullopt.
         */
        std::optional<CachedArtist> GetCachedArtist(const std::string& ChannelId) const;
        /** @brief Charts for a country ("ZZ" = global); the picker options come back in ShelfPage::Countries. v3. */
        void GetCharts(const std::string& CountryCode, Completion<ShelfPage> Done);

        // --- Search ---
        void Search(const std::string& Query, const std::string& ChipParams, Completion<Pages::SearchResults> Done);
        void GetSearchSuggestions(const std::string& Partial, Completion<std::vector<std::string>> Done);
        /** @brief Local library search (synchronous: under 5 ms). Empty PlaylistId = library-wide. */
        std::vector<LibraryHit> SearchLibrary(const std::string& Query, const std::string& PlaylistId = {}, std::size_t MaxResults = 50) const;

        // --- Library ---
        /** @brief Current library snapshot (never null). */
        std::shared_ptr<const LibrarySnapshot> GetLibrary() const;
        /**
         * @brief Asks for a library sync (progress as Events::LibrarySyncProgress). Returns playlists re-fetched.
         *
         * v8: goes through the sync scheduler (ADR-0170), so it coalesces with a sync that is
         * already running or waiting (the one running answers this request too). The engine also
         * syncs by itself on sign-in, account switch, first start without a library, periodically
         * and when the app comes back to the foreground (SetAppActive).
         */
        void SyncLibrary(Completion<int> Done);
        /** @brief v8: a full library sync is running. */
        bool IsLibrarySyncing() const;
        /** @brief v8: the background sync interval in minutes (0 = manual only). See EngineOptions::LibrarySyncIntervalMinutes. */
        void SetLibrarySyncInterval(int Minutes);
        /**
         * @brief v8: the app window went to the background (false) or came back (true). Coming back
         *        after more than a few minutes away syncs the library (debounced, rate-limited, at
         *        most every 5 minutes) to pick up edits made in the browser or on the phone.
         */
        void SetAppActive(bool bActive);

        // --- Playback / queue ---
        /** @brief Replaces the queue and starts playing at StartIndex. */
        void PlayTracks(const std::vector<Track>& Tracks, std::size_t StartIndex, QueueContext Context);
        /** @brief Starts a radio for VideoId (watch-next queue). */
        void PlayRadio(const std::string& VideoId, Completion<void> Done);
        /**
         * @brief Plays a watch playlist: a playlist radio ("RDAMPL" + id), an artist's shuffle or
         *        radio (Artist::ShuffleId / RadioId). v3.
         * @param VideoId Track to start at; empty = the playlist's first item.
         */
        void PlayWatchPlaylist(const std::string& PlaylistId, const std::string& VideoId, Completion<void> Done);
        /** @brief Non-blocking playback commands and snapshot. */
        PlaybackController& Playback();
        /** @brief The play queue (thread-safe; edits publish Events::QueueChanged on the next tick). */
        QueueModel& Queue();
        /** @brief Output devices (WASAPI enumeration runs on a worker). v3. */
        void ListOutputDevices(Completion<std::vector<OutputDevice>> Done);
        /** @brief Native output device by OutputDevice::Id; empty = system default (follows Windows). Switches mid-track. v3. */
        void SetOutputDevice(const std::string& DeviceId);
        /** @brief "Related" shelves for a track (watch-next related browse; two rate-limited requests). v3. */
        void GetRelated(const std::string& VideoId, Completion<ShelfPage> Done);

        // --- Mutations ---
        // v8: each one edits the local library at once (LibraryEdits, restored if the request
        // fails), publishes LibraryUpdated, and then re-fetches only the part it touched
        // (debounced, rate-limited; ADR-0171): a playlist, the playlist list, liked songs, the
        // saved albums or the subscriptions. If the server disagrees, the local copy follows it.
        void RateTrack(const std::string& VideoId, LikeStatus Rating, Completion<void> Done);
        /**
         * @brief v8: rates a playlist. For an album's audio playlist (Album::AudioPlaylistId,
         *        "OLAK5uy_…") Like saves the album to the library and Indifferent removes it; for
         *        another playlist Like saves it to the library and Indifferent removes it.
         * @param AlbumBrowseId The album's browse id, so a removal can drop its card at once (may be empty).
         */
        void RatePlaylist(const std::string& PlaylistId, LikeStatus Rating, Completion<void> Done, const std::string& AlbumBrowseId = {});
        void CreatePlaylist(const std::string& Title, const std::string& Description, const std::string& Privacy, Completion<std::string> Done);
        /** @brief Creates a playlist that already holds VideoIds (one request; "save queue as playlist"). Returns its id. v3. */
        void CreatePlaylist(const std::string& Title, const std::string& Description, const std::string& Privacy, const std::vector<std::string>& VideoIds,
                            Completion<std::string> Done);
        void DeletePlaylist(const std::string& PlaylistId, Completion<void> Done);
        void EditPlaylist(const std::string& PlaylistId, const std::vector<PlaylistEdit>& Edits, Completion<void> Done);
        /** @brief Subscribe or unsubscribe. Params: Artist::SubscribeParams (sent with a subscribe, as the web client does; may be empty). */
        void SetSubscribed(const std::string& ChannelId, bool bSubscribe, Completion<void> Done, const std::string& Params = {});

        // --- Offline downloads (v3) ---
        /**
         * @brief Downloads tracks into the encrypted audio cache and pins them (one at a time,
         *        progress as Events::DownloadProgressChanged). Needs a signed-in session.
         */
        void DownloadTracks(const std::vector<std::string>& VideoIds);
        /**
         * @brief v24: the same with each track's title, artists and cover, which the downloads list
         *        then has offline and after a restart. The queue is saved (encrypted): unfinished
         *        tracks continue on the next start from the bytes already on disk (ADR-0354).
         *        States arrive as Events::DownloadItemChanged.
         */
        void QueueDownloads(const std::vector<DownloadTrack>& Tracks);
        /** @brief v24: queues every failed download again. */
        void RetryDownloads();
        /** @brief v24: drops every queued and running download (finished ones are kept). */
        void CancelDownloads();
        /** @brief v24: cancels everything and deletes every download from disk. */
        void RemoveAllDownloads(Completion<void> Done);
        /** @brief v24: state of one track (None if it is no download). Cheap: rows ask for it. */
        DownloadItem GetDownloadItem(const std::string& VideoId) const;
        /** @brief v24: the running download, the queue in order, then the failed ones. */
        std::vector<DownloadItem> GetDownloadItems() const;
        /** @brief v24: counters and the running track, without copying the queue (notification). */
        DownloadSummary GetDownloadSummary() const;
        /** @brief v24: the platform pauses or allows downloads (EngineOptions::bDownloadsSuspended). */
        void SetDownloadsSuspended(bool bSuspend);
        /** @brief Releases offline pins and drops queued or failed ones (files stay as ordinary, evictable cache). */
        void RemoveDownloads(const std::vector<std::string>& VideoIds, Completion<void> Done);
        /** @brief True if the track is queued or downloading. */
        bool IsDownloadPending(const std::string& VideoId) const;

        // --- Lyrics ---
        /** @brief Plain YTM lyrics for a track (nullopt if it has none). GetSyncedLyrics supersedes it. */
        void GetLyrics(const std::string& VideoId, Completion<std::optional<Pages::PlainLyrics>> Done);
        /**
         * @brief The best lyrics for a track through the provider chain (plan 8.1, v4): YTM timed,
         *        then LRCLIB, then YTM plain, cached on disk with the source attribution.
         *
         * A cache hit answers without any network. On a miss: one `next` (lyrics browse id plus
         * title/artist/album/duration; the queue or `music/get_queue` fill gaps), then the
         * providers, all rate-limited. Document::OffsetMs carries the stored nudge.
         * @param Done nullopt when no provider has lyrics (remembered for a day); an error for
         *        a bad id or when every provider failed (not cached, so a retry can succeed).
         */
        void GetSyncedLyrics(const std::string& VideoId, Completion<std::optional<Lyrics::Document>> Done);
        /**
         * @brief Saves the user's lyrics nudge for a track (8.2.3, v4), on a worker. Rounded to
         *        50 ms and clamped to Â±10 s; 0 removes it. Positive = lyrics later. The UI applies
         *        the same value to the Document it holds (OffsetMs); the next GetSyncedLyrics returns it.
         */
        void SetLyricsOffset(const std::string& VideoId, std::int64_t OffsetMs);
        /** @brief LRCLIB on or off (`lyrics.lrclib`, v4). Off: no request goes to lrclib.net. */
        void SetLrclibEnabled(bool bEnabled);

        // --- Updates (v5, plan 9.10.3) ---
        /**
         * @brief Asks GitHub Releases whether a newer version exists, on a worker. Notify only:
         *        nothing is downloaded or run (UpdateChecker, ADR-0081).
         * @param bForce False for the daily check (skipped if the last one was under 24 h ago),
         *        true for "Check now".
         * @param Done The result; Update is set when a newer release exists.
         */
        void CheckForUpdate(bool bForce, Completion<UpdateCheckResult> Done);
        /**
         * @brief Position of the current track from the audio sample clock (v4, plan 8.3.1).
         *
         * Lock-free and cheap: call it every display frame (lyrics). With the native backend it
         * advances every audio period; with the fallback, or while loading, it is the last
         * published position (Events tick, ~1 Hz). Pair it with Lyrics::Locate.
         */
        std::chrono::milliseconds GetPlaybackPosition() const;

        // --- Listening history (v3, in progress) ---
        /**
         * @brief Recent plays from the local history (`listening.db`), newest first. v3.
         * @param Limit At most this many plays (clamped to 1..1000).
         * @param Done Gets an empty list when history is unavailable (never an error for that).
         */
        void GetListeningHistory(int Limit, Completion<std::vector<PlayRecord>> Done);
        /**
         * @brief Deletes one play and its residue (HistoryRecorder::DeletePlay). v3.
         * @param InstanceId The play-instance id from PlayRecord.
         */
        void DeleteHistoryPlay(const std::string& InstanceId, Completion<void> Done);
        /** @brief Wipes all listening history, including backup and quarantined copies. v3. */
        void ClearListeningHistory(Completion<void> Done);

        // --- One-time YouTube Music history import (v6, plan 5.9.6) ---
        /** @brief Where the import stands (no network). */
        void GetHistoryImportStatus(Completion<HistoryImportStatus> Done);
        /**
         * @brief Imports YouTube Music's own history page once into `imported_history`, which no
         *        stat reads (HistoryBackfill, ADR-0120). The user starts it (Settings); it is never
         *        started by itself. Pages one rate-limited request at a time, at most
         *        HistoryBackfill::HardPageCap pages; resumes if interrupted.
         * @param Done NotSignedIn without a session; InvalidState if it already ran or is running.
         */
        void ImportYouTubeHistory(Completion<HistoryImportStatus> Done);
        /** @brief Imported rows, most recent first (labelled "from YouTube Music" in the UI). */
        void GetImportedHistory(int Limit, Completion<std::vector<ImportedHistoryEntry>> Done);
        /** @brief Deletes the imported rows; the import stays done. */
        void DeleteImportedHistory(Completion<void> Done);

        // --- Images ---
        /** @brief Thumbnail bytes at a size (allowlisted image hosts only). */
        void GetThumbnail(const std::string& Url, int SizePx, Completion<std::string> Done);

        // --- Settings and offline (v3) ---
        /** @brief Cache size, folder and the offline downloads (a locked copy of the inventory, cheap). */
        AudioCacheInfo GetAudioCacheInfo() const;
        /** @brief Changes the size limit for unpinned tracks and evicts down to it (on a worker). */
        void SetAudioCacheLimit(std::uint64_t MaxBytes);
        /** @brief Deletes every cached track that isn't an offline download. */
        void ClearAudioCache(Completion<void> Done);
        /**
         * @brief Makes a track an offline download (fetching it first if it isn't cached) or releases one.
         * @param VideoId 11-character video id.
         * @param bDownloaded True to pin, false to unpin (the file stays as ordinary, evictable cache).
         * @param Done NotSignedIn if a download needs a session; InvalidState without a cache. v24:
         *             the track goes through the download queue, and Done runs when it is finished,
         *             failed or cancelled.
         */
        void SetDownloaded(const std::string& VideoId, bool bDownloaded, Completion<void> Done);
        /** @brief True if VideoId is an offline download. */
        bool IsDownloaded(const std::string& VideoId) const;
        /** @brief Loudness normalisation on or off, from the next track on. */
        void SetLoudnessNormalization(bool bEnabled);
        /** @brief Crossfade length in seconds (clamped to 0..12), live. Applies to the next transition (ADR-0247). */
        void SetCrossfadeSeconds(int Seconds);
        /** @brief v20: gapless playback on or off, live (ADR-0247). Matters only with crossfade 0. */
        void SetGapless(bool bEnabled);

        // --- Network policy (v22, ADR-0342, ADR-0343) ---
        /**
         * @brief The per-network settings, live: quality on Wi-Fi and on mobile data, prefetch on
         *        mobile data, downloads only on Wi-Fi, download quality. EngineOptions sets them at
         *        startup; Settings.UnmeteredQuality replaces EngineOptions::Quality.
         *
         * The engine re-decides (DecideNetworkPolicy) on every change of these or of the network
         * (kind and Data Saver come from IAndroidHost; the desktop is always unmetered) and sends
         * Events::NetworkPolicyChanged when the decision changes (v24: and when the settings do). New streams use the new quality;
         * the track playing keeps its own. Prefetch and the download queue pause and resume.
         */
        void SetNetworkPolicy(const NetworkPolicySettings& Settings);
        /** @brief The settings last set. */
        NetworkPolicySettings GetNetworkPolicySettings() const;
        /** @brief What the engine does on the current network. */
        NetworkPolicyDecision GetNetworkPolicy() const;

        // --- Sleep timer (v22, ADR-0344, ADR-0345) ---
        /**
         * @brief Pauses playback after Length (clamped to 1 s..24 h), fading out over the last
         *        10 s through the engine gain (the volume setting doesn't move). Replaces a running
         *        timer. Events::SleepTimerChanged reports the remaining time.
         */
        void SetSleepTimer(std::chrono::milliseconds Length);
        /**
         * @brief Stops when the current track ends, fading out over its last 10 s. The next item
         *        of the queue stays cued (play resumes with it). Gapless and crossfade are off
         *        until then. Replaces a running timer.
         */
        void SetSleepTimerEndOfTrack();
        /** @brief Turns the sleep timer off and restores the gain. */
        void CancelSleepTimer();
        /** @brief The sleep timer now. */
        SleepTimerState GetSleepTimer() const;

        // --- Assistant and Liner Notes (v10 on the assistant branch, plan 13.7, 13.8) ---
        /**
         * @brief The built-in assistant: settings, consent, keys (write-only), the conversation.
         *        Off by default; nothing is sent until the user enables it, picks a provider and
         *        accepts that provider's disclosure. See AssistantService.
         */
        AssistantService& Assistant();
        /**
         * @brief The year's Liner Notes story from local stats (StatsService over the active
         *        identity's listening.db). No network. Imported YouTube Music history is not counted.
         * @param Year Calendar year (2000..2200).
         */
        void GetLinerNotes(int Year, Completion<LinerNotesStory> Done);
        /**
         * @brief An optional AI paragraph for the year's Liner Notes, through the assistant (same
         *        gates: enabled, consent, key, spend caps). The stats go as quoted data; the reply
         *        comes back as plain text without links.
         */
        void NarrateLinerNotes(int Year, Completion<std::string> Done);

        // --- In-engine services (v9, Phase 13 MCP) ---
        /**
         * @brief The InnerTube music API, for in-engine services that run on TaskPool workers with
         *        their own stop tokens (the MCP tool host, so `notifications/cancelled` aborts the
         *        request). Every call still goes through the account RateLimiter.
         * @warning Blocking. Never call it on the GUI thread. Not for UI adapters: they use the
         *          Completion commands above.
         */
        MusicApi& Music();
        /** @brief Where `listening.db` lives (StatsService opens its own read-only connection to it). v9. */
        std::filesystem::path GetListeningDbPath() const;
        // --- The Jam (v8, plan 10.6) ---
        /**
         * @brief The Jam client: create/join/leave, room commands and the room snapshot.
         *
         * Created on first use (that loads or creates the DPAPI-protected install key,
         * `jam-key.bin`). Its commands never block; state arrives as Events::JamChanged,
         * JamChat, JamReactions and JamNotice. While in a Jam the room drives local playback
         * (the queue mirrors the room, auto-advance off); leaving hands it back. The profile
         * sent to the server is the account's display name and avatar only, as self-asserted
         * claims: no cookie or token of the YouTube account ever goes to a Jam server.
         */
        JamClient& Jam();
        /** @brief Adds an engine Track to the Jam queue (converted to the protocol's track). v8. */
        void JamAddTrack(const Track& Song);
        // --- Migration and two-way sync (v17, ADR-0191 to ADR-0195) ---
        /**
         * @brief The Spotify migration (no cap) and the optional two-way sync. Created on first use.
         *
         * Every YouTube Music call it makes goes through MusicApi (account RateLimiter) plus its
         * own slow bucket; writes go through this Engine's mutation commands. Spotify tokens stay
         * inside the service (sealed refresh token); the snapshot carries none. Two-way sync is
         * off until the user confirms a previewed setup, and runs in the app only.
         */
        MigrationService& Migration();
        // --- Unrecorded Connect (v18, plan 10.10) ---
        /**
         * @brief Connect: this device in the user's own group of devices (pairing, presence,
         *        transfers, remote control). docs/jam/CONNECT.md.
         *
         * Created on first use with the same install key as the Jam (`jam-key.bin`); nothing is
         * sent anywhere until the device is in a group (the app calls Start, which connects only
         * if `connect-group.bin` exists, and AddDevice / JoinWithCode make one). State arrives as
         * Events::ConnectChanged and ConnectNoticeRaised; a remote asking for another volume as
         * ConnectVolumeRequested (the app owns the volume). Only public track metadata, position
         * and volume travel, sealed between the devices; never anything of the YouTube session.
         */
        ConnectClient& Connect();
        // --- Audio visualizer (v12, UI polish 2026-11-27) ---
        /**
         * @brief Turns the Player's audio tap on or off (docs/engine/AUDIO_PIPELINE.md "Audio tap").
         *
         * Off (the default), the audio callback skips the tap after one relaxed atomic load, so a
         * hidden, minimised or disabled visualizer costs nothing. The UI turns it on only while a
         * visualizer is on screen.
         */
        void SetAudioSpectrumEnabled(bool bEnabled);
        /**
         * @brief The visualizer levels for this display frame: 32 log-spaced bands, RMS, peak and
         *        a beat pulse, smoothed and normalised to 0..1.
         *
         * Computes on the caller's thread (one 2048-point FFT, tens of microseconds), never on the
         * audio thread: call it once per frame from the UI tick. A second thread calling at the same
         * time gets the last finished frame (a short mutex-guarded copy, never the FFT; ADR-0234). With no fresh audio (paused, idle, the tap
         * off) the levels ease to 0. On the WebView2 fallback there is no PCM:
         * `bPcmAvailable` is false.
         * @param Out The levels.
         * @return Out.bLive: true when this frame came from fresh native audio.
         */
        bool GetAudioSpectrum(AudioSpectrum& Out);

    private:
        Engine();
        struct Impl;
        std::unique_ptr<Impl> Pimpl;
    };
} // namespace unsignedhx
