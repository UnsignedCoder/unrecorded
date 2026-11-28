#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "engine/Public/Assistant/ApiKeyStore.h"
#include "engine/Public/Core/RateLimiter.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/Core/TaskPool.h"
#include "engine/Public/Migration/MatchCache.h"
#include "engine/Public/Migration/MigrationJob.h"
#include "engine/Public/Migration/MigrationTypes.h"
#include "engine/Public/Migration/SpotifyClient.h"
#include "engine/Public/Migration/SyncPlanner.h"
#include "engine/Public/Migration/YtmTarget.h"

namespace unsignedhx {
    /** @brief A playlist of the loaded source, as the "pick what to migrate" list shows it. */
    struct MigrationSourcePlaylist {
        /** Name (untrusted). */
        std::string Name;
        /** Songs read. */
        int Tracks = 0;
        /** Songs Spotify reports (more than Tracks when unreadable rows were skipped). */
        int TotalItems = 0;
        /** Items could be read (development mode withholds playlists the user doesn't own). */
        bool bReadable = true;
        /** Owned or collaborative. */
        bool bOwned = true;
        /** Spotify playlist id (empty from the export). Public, not a secret. */
        std::string SpotifyId;
    };

    /** @brief Counts of the loaded source. */
    struct MigrationSourceSummary {
        SourceOrigin Origin = SourceOrigin::None;
        int Liked = 0;
        int Albums = 0;
        int Artists = 0;
        int Skipped = 0;
        std::vector<MigrationSourcePlaylist> Playlists;
    };

    /** @brief One song waiting for the user's decision. */
    struct MigrationReviewItem {
        /** Opaque key (SourceTrack::Key). */
        std::string Key;
        std::string Title;
        std::string Artists;
        std::string Album;
        int DurationMs = 0;
        MatchConfidence Confidence = MatchConfidence::Pending;
        std::vector<MatchCandidate> Candidates;
    };

    /** @brief How two-way sync starts. */
    enum class SyncStartMode : std::uint8_t {
        /** After a migration: merge (songs on only one side are added to the other; nothing is removed). */
        Merge,
        /** YouTube Music is the source of truth: Spotify is made to match it. */
        SourceIsYtm,
        /** Spotify is the source of truth: YouTube Music is made to match it. */
        SourceIsSpotify,
    };

    /** @brief A pair to sync, as the setup chooses it. */
    struct SyncPairSetup {
        /** Liked Songs on both sides. */
        bool bLikedSongs = false;
        /** Spotify playlist id (owned). */
        std::string SpotifyPlaylistId;
        /** YouTube Music playlist id (owned). */
        std::string YtmPlaylistId;
        /** Display name. */
        std::string Name;
    };

    /** @brief One sync pair as the UI sees it. */
    struct SyncPairView {
        /** Stable id ("liked" or "pl-<n>"). */
        std::string Id;
        std::string Name;
        bool bLikedSongs = false;
        /** "idle", "syncing", "needs_confirmation", "paused", "error". */
        std::string Status;
        /** Why (plain text, ours). */
        std::string StatusText;
        std::int64_t LastSyncAtUnix = 0;
        /** Songs linked on both sides. */
        int Linked = 0;
        /** The plan waiting for confirmation (guard, or setup preview). At most 500 rows are kept for display. */
        std::vector<SyncChange> Pending;
        int PendingAdds = 0;
        int PendingRemoves = 0;
        /** Songs added on one side that couldn't be found on the other. */
        int Unmatched = 0;
        /** The last applied sync can be undone. */
        bool bCanUndo = false;
    };

    /** @brief Everything the Migrate & sync page shows. No tokens, codes or verifiers. */
    struct MigrationSnapshot {
        // --- Spotify ---
        bool bSpotifyConnected = false;
        bool bConnecting = false;
        /** Spotify display name (untrusted). */
        std::string SpotifyName;
        // --- Source ---
        MigrationSourceSummary Source;
        bool bLoadingSource = false;
        /** "Reading Liked Songs (1,200 of 5,000)" while loading (ours). */
        std::string SourceProgress;
        // --- Migration ---
        MigrationPhase Phase = MigrationPhase::Idle;
        bool bPaused = false;
        bool bRunning = false;
        MigrationCounts Counts;
        /** The song being worked on (untrusted text). */
        std::string CurrentItem;
        /** The last problem (ours, plain text). */
        std::string LastError;
        // --- Sync ---
        bool bSyncEnabled = false;
        bool bSyncBusy = false;
        int PollMinutes = 15;
        std::int64_t LastPollUnix = 0;
        std::vector<SyncPairView> Pairs;
        /** A setup preview waits for Confirm (nothing has changed yet). */
        bool bSetupPending = false;
        /** The previewed pairs (with their plans) while bSetupPending. */
        std::vector<SyncPairView> SetupPairs;
        SyncStartMode SetupMode = SyncStartMode::Merge;
        /** The sync (or the job) belongs to another YouTube Music account than the active one. */
        bool bAccountMismatch = false;
    };

    /** @brief How the service is built (tests replace the transport, the target and the pacing). */
    struct MigrationServiceOptions {
        /** `<DataDir>/migration`. */
        std::filesystem::path Directory;
        /** YouTube Music side (not owned; outlives the service). */
        IYtmTarget* Ytm = nullptr;
        /** Spotify transport (HttpClient::Send in production). */
        SpotifyClient::SendFn SpotifySend;
        /** Spotify hosts. */
        SpotifyEndpoints Endpoints;
        /** Refresh-token protection (TPM over DPAPI by default). */
        SecretProtectorOptions KeyProtection;
        /** Called on the worker whenever the snapshot changed (the engine publishes Events::MigrationChanged). */
        std::function<void(const MigrationSnapshot&)> OnChanged;
        /**
         * The migration's own slow bucket for YouTube Music, on top of the global InnerTube limiter:
         * burst 1, one call every 2.5 s plus up to 1.5 s jitter (about 1,000 calls an hour). A
         * 5,000-song library takes hours by design (ADR-0194).
         */
        double PaceCapacity = 1.0;
        double PaceRefillPerSecond = 0.4;
        std::chrono::milliseconds PaceJitter{1500};
        /** Wait after a rate-limit or network error before the next try. */
        std::chrono::milliseconds ErrorBackoff{std::chrono::seconds{60}};
        /** How often the ticker checks whether a sync poll is due (tests shorten it). */
        std::chrono::milliseconds TickInterval{std::chrono::seconds{30}};
        /** Mass-change guard. */
        SyncGuardLimits Guard;
        /** Start the sync ticker (off in most tests). */
        bool bStartTicker = true;
    };

    /**
     * @brief The built-in migration (Spotify to YouTube Music, no cap) and the optional two-way
     *        sync (ADR-0191 to ADR-0195). Behind Engine::Migration().
     *
     * - **Connect**: Authorization Code with PKCE through the system browser and a one-shot
     *   127.0.0.1 listener (OAuthLoopbackListener). The user's own Spotify app client id comes from
     *   settings (`migration.spotify_client_id`). The refresh token is sealed in
     *   `migration/spotify.key` (ApiKeyStore: SecretProtector, TPM over DPAPI) and never leaves the
     *   engine.
     * - **Or import** the "Download your data" export (SpotifyExport): read only, no API.
     * - **Migrate**: a resumable MigrationJob run one step at a time on the service's worker, every
     *   YouTube Music call paced by the slow bucket; verdicts in MatchCache; uncertain songs wait
     *   in the review list.
     * - **Sync** (off by default, never enabled by itself): pairs, baselines, polls every
     *   PollMinutes while the app runs, the guard, snapshots before destructive applies and Undo.
     *   It runs in the app, not on a server: a server would need both accounts' credentials.
     *
     * Files in Directory: `spotify.json` (client id, display name; no secrets), `spotify.key`,
     * `matches.json`, `job.json`, `sync.json`, `snapshots/` (both sides before each destructive
     * sync, last 10 per pair).
     *
     * @note Thread-safe. Commands return at once; work runs on one worker thread (so the job, the
     *       sync and source loads never overlap: one stream of requests per account). The
     *       Spotify sign-in waits on its own thread.
     */
    class MigrationService {
    public:
        explicit MigrationService(MigrationServiceOptions InOptions);
        ~MigrationService();
        MigrationService(const MigrationService&) = delete;
        MigrationService& operator=(const MigrationService&) = delete;

        /** @brief Current state (a copy; cheap). */
        MigrationSnapshot GetSnapshot() const;

        // --- Spotify connection ---
        /**
         * @brief Signs in to Spotify: opens the authorize page through OpenBrowser and waits (up to
         *        3 minutes) for the redirect to 127.0.0.1.
         * @param ClientId The user's Spotify app client id (32 hex characters).
         * @param Port Loopback port registered in the Spotify app (0 = any).
         * @param OpenBrowser Opens an https URL in the system browser; false if it couldn't.
         * @param Done Worker thread; InvalidArgument for a bad client id, Timeout, Cancelled.
         */
        void ConnectSpotify(const std::string& ClientId, std::uint16_t Port, std::function<bool(const std::string&)> OpenBrowser,
                            std::function<void(Result<void>)> Done);
        /** @brief Stops a waiting sign-in. */
        void CancelConnect();
        /** @brief Forgets the Spotify tokens and turns sync off (pairs are kept, paused). */
        void DisconnectSpotify(std::function<void(Result<void>)> Done);

        // --- Source ---
        /** @brief Reads Liked Songs, playlists (owned ones with items), albums and artists from Spotify. */
        void LoadFromSpotify(std::function<void(Result<MigrationSourceSummary>)> Done);
        /** @brief Reads a Spotify data export (folder or files). */
        void ImportExport(std::vector<std::filesystem::path> FilesOrFolder, std::function<void(Result<MigrationSourceSummary>)> Done);

        // --- Migration ---
        /** @brief Starts a new job from the loaded source (replaces a finished one; refuses while one is unfinished). */
        void StartMigration(const MigrationSelection& Selection, std::function<void(Result<void>)> Done);
        /** @brief Pauses after the current step. */
        void Pause();
        /** @brief Resumes a paused job (also one restored from disk). */
        void Resume();
        /** @brief Cancels the job (what was written stays). */
        void Cancel();
        /** @brief Forgets a finished or cancelled job (the match cache stays). */
        void ClearJob();
        /** @brief Songs waiting for review (Uncertain first, then NotFound), at most Limit. */
        std::vector<MigrationReviewItem> GetReviewItems(std::size_t Limit = 500) const;
        /** @brief The user picked a candidate (VideoId) or skipped (empty VideoId) a review item. */
        Result<void> ResolveReview(const std::string& Key, const std::string& VideoId);
        /** @brief Searches YouTube Music with the user's own query for a review item (paced). */
        void SearchForReview(const std::string& Key, const std::string& Query, std::function<void(Result<std::vector<MatchCandidate>>)> Done);
        /** @brief Writes what was resolved in review (back to Writing, then Review or Done). */
        void ApplyReview();

        // --- Two-way sync ---
        /**
         * @brief Reads both sides of each pair and computes what enabling sync would change.
         *        Nothing is written: the preview waits for ConfirmSyncSetup.
         */
        void PreviewSyncSetup(SyncStartMode Mode, std::vector<SyncPairSetup> Pairs, std::function<void(Result<void>)> Done);
        /** @brief Applies the previewed setup (snapshots first), then turns two-way sync on. */
        void ConfirmSyncSetup(std::function<void(Result<void>)> Done);
        /** @brief Drops a setup preview without changing anything. */
        void DiscardSyncSetup();
        /** @brief The off switch (pairs and baselines are kept; turning it back on resumes two-way). */
        void SetSyncEnabled(bool bEnabled);
        /** @brief Minutes between polls (5..1440). */
        void SetPollMinutes(int Minutes);
        /** @brief Polls every pair now (the usual guard applies). */
        void SyncNow(std::function<void(Result<void>)> Done);
        /** @brief Dry run: computes every pair's plan and stores it as the pending preview, applying nothing. */
        void PreviewSyncNow(std::function<void(Result<void>)> Done);
        /** @brief Applies (bApply) or declines a plan the guard held back. */
        void ResolvePending(const std::string& PairId, bool bApply, std::function<void(Result<void>)> Done);
        /** @brief Undoes the last applied sync of a pair. */
        void UndoLastSync(const std::string& PairId, std::function<void(Result<void>)> Done);
        /** @brief Removes a pair from the sync. */
        void RemovePair(const std::string& PairId);

    private:
        struct Impl;
        std::unique_ptr<Impl> Pimpl;
    };
} // namespace unsignedhx
