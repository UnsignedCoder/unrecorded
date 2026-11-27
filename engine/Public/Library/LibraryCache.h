#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx {
    /** @brief An immutable snapshot of the user's library (what `metadata.json` stores). */
    struct LibrarySnapshot {
        int SchemaVersion = 1;
        std::int64_t FetchedAtUnix = 0;
        std::vector<Playlist> Playlists;      ///< Includes "LM" (liked songs) with tracks
        std::vector<Card> Albums;
        std::vector<Card> Artists;
        std::vector<Card> Subscriptions;

        nlohmann::json ToJson() const;
        /** @brief Validates against the embedded metadata schema, then parses. */
        static Result<LibrarySnapshot> FromJson(const nlohmann::json& Json);
        /** @brief Finds a playlist by id (with or without "VL"). */
        const Playlist* FindPlaylist(std::string_view Id) const;
    };

    /** @brief The embedded `metadata_schema.json` (2.1.2). */
    const nlohmann::json& GetMetadataSchema();

    /**
     * @brief Where library data comes from. MusicApi in production, a fake in tests.
     * @see MakeMusicApiLibrarySource
     */
    class ILibrarySource {
    public:
        virtual ~ILibrarySource() = default;
        virtual Result<std::vector<Card>> GetLibraryPlaylists(const std::stop_token& Token) = 0;
        virtual Result<Playlist> GetPlaylist(const std::string& Id, const std::stop_token& Token) = 0;
        virtual Result<std::vector<Card>> GetLibraryAlbums(const std::stop_token& Token) = 0;
        virtual Result<std::vector<Card>> GetLibraryArtists(const std::stop_token& Token) = 0;
        virtual Result<std::vector<Card>> GetLibrarySubscriptions(const std::stop_token& Token) = 0;
    };

    class MusicApi;
    /** @brief ILibrarySource over MusicApi (follows shelf continuations). */
    std::unique_ptr<ILibrarySource> MakeMusicApiLibrarySource(MusicApi& Api);

    /**
     * @brief Holds the current library snapshot and persists it (doc §4.3 LibraryCacheManager).
     *
     * Two-phase start: LoadFromDisk() gives a usable library in milliseconds from the last
     * session's `metadata.json`; a background sync later Publish()es a fresh one. Snapshots
     * are immutable and swapped atomically, so readers (UI, search) never lock or see a
     * half-updated library.
     *
     * Saves are schema-validated and atomic (temp + rename). An unchanged library (same
     * checksum) doesn't re-notify listeners.
     *
     * The library belongs to one account identity (1.7.3): Rebind() points the manager at another
     * identity's file and bumps the epoch, so a sync that started for the previous identity can't
     * publish into the new one (Publish with ExpectedEpoch).
     *
     * @note Thread-safe: MetadataFile, Current, CurrentChecksum, Epoch and OnUpdated are guarded by Mutex.
     */
    class LibraryCacheManager {
    public:
        using UpdatedCallback = std::function<void(std::shared_ptr<const LibrarySnapshot>)>;

        explicit LibraryCacheManager(std::filesystem::path InMetadataFile);

        /** @brief Warm start. NotFound on first run; SchemaViolation if the file is stale or corrupt (it's then ignored). */
        Result<void> LoadFromDisk();
        /** @brief Current snapshot (never null; empty before the first load or sync). */
        std::shared_ptr<const LibrarySnapshot> GetLibrary() const;
        /**
         * @brief Saves and swaps in a new snapshot. Returns false if it's identical to the current one.
         * @param ExpectedEpoch GetEpoch() when the snapshot's sync started; Cancelled if a Rebind happened since.
         */
        Result<bool> Publish(LibrarySnapshot Snapshot, std::optional<std::uint64_t> ExpectedEpoch = std::nullopt);
        void SetUpdatedCallback(UpdatedCallback Callback);

        /**
         * @brief Switches to another identity's file (account switch, 1.7.3): the current snapshot
         *        becomes empty and the epoch is bumped. Call LoadFromDisk() next for a warm start.
         *        Listeners are not notified (the engine publishes after loading).
         */
        void Rebind(std::filesystem::path InMetadataFile);

        /** @brief Bumped by every Rebind. */
        std::uint64_t GetEpoch() const;

    private:
        /** metadata.json of the active identity. */
        std::filesystem::path MetadataFile;
        /** Guards every member. */
        mutable std::mutex Mutex;
        /** Current snapshot (never null). */
        std::shared_ptr<const LibrarySnapshot> Current;
        /** Checksum of Current without fetched_at. */
        std::string CurrentChecksum;
        /** Rebind counter. */
        std::uint64_t Epoch = 0;
        /** Listener for published snapshots. */
        UpdatedCallback OnUpdated;
    };

    /** @brief Sync progress for the UI ("Syncing playlists 4/12"). */
    struct SyncProgress {
        std::string Stage;
        int Done = 0;
        int Total = 0;
    };

    /**
     * @brief Fetches the library from YTM into a new snapshot, incrementally (plan 5.2).
     *
     * A playlist whose track count and title are unchanged since the previous snapshot is
     * reused without being re-fetched (fewer requests: faster, and kinder to the account's
     * rate limits). Liked songs are always refreshed.
     *
     * @note Blocking. Run it on a TaskPool worker. Honours the stop token between requests.
     */
    class SyncService {
    public:
        using ProgressCallback = std::function<void(const SyncProgress&)>;

        SyncService(ILibrarySource& InSource, LibraryCacheManager& InCache);

        /** @brief Runs one full sync. Returns the number of playlists actually re-fetched. */
        Result<int> RunOnce(const std::stop_token& Token, const ProgressCallback& OnProgress = {});

    private:
        ILibrarySource& Source;
        LibraryCacheManager& Cache;
    };
} // namespace unsignedhx
