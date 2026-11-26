#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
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
     */
    class LibraryCacheManager {
    public:
        using UpdatedCallback = std::function<void(std::shared_ptr<const LibrarySnapshot>)>;

        explicit LibraryCacheManager(std::filesystem::path InMetadataFile);

        /** @brief Warm start. NotFound on first run; SchemaViolation if the file is stale or corrupt (it's then ignored). */
        Result<void> LoadFromDisk();
        /** @brief Current snapshot (never null; empty before the first load or sync). */
        std::shared_ptr<const LibrarySnapshot> GetLibrary() const;
        /** @brief Saves and swaps in a new snapshot. Returns false if it's identical to the current one. */
        Result<bool> Publish(LibrarySnapshot Snapshot);
        void SetUpdatedCallback(UpdatedCallback Callback);

    private:
        std::filesystem::path MetadataFile;
        mutable std::mutex Mutex;
        std::shared_ptr<const LibrarySnapshot> Current;
        std::string CurrentChecksum;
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
