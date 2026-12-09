#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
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
        /**
         * @brief The header and first batch of a playlist (one request; `ContinuationToken` set
         *        when there is more). Lets a refresh confirm an unchanged playlist without
         *        walking every continuation. The default fetches the whole playlist.
         */
        virtual Result<Playlist> GetPlaylistHead(const std::string& Id, const std::stop_token& Token) { return GetPlaylist(Id, Token); }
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
     * @note Thread-safe: MetadataFile, Current, CurrentChecksum, Epoch, OnUpdated and Writer are
     *       guarded by Mutex, which is only ever held for a few copies: GetLibrary (the GUI thread)
     *       never waits for the disk. Everything that writes or rebinds (Publish, Update, Rebind,
     *       LoadFromDisk) takes WriteMutex first and holds it across the file write (ADR-0235).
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
        /**
         * @brief Read-modify-publish as one step: Edit gets a copy of the current snapshot, and
         *        no other Publish or Update can slip in between the read and the write (a
         *        mutation's local edit and a targeted refresh never lose each other's changes).
         * @param Edit Changes the copy; returns false to publish nothing.
         * @param ExpectedEpoch As for Publish.
         * @return Whether a changed snapshot was published.
         */
        Result<bool> Update(const std::function<bool(LibrarySnapshot&)>& Edit, std::optional<std::uint64_t> ExpectedEpoch = std::nullopt);
        void SetUpdatedCallback(UpdatedCallback Callback);

        /** @brief Writes metadata.json: WriteFileAtomic unless a test replaced it. */
        using FileWriter = std::function<Result<void>(const std::filesystem::path&, std::span<const std::uint8_t>)>;
        /** @brief Tests only: replaces the disk write (to hold a write open and check who waits for it). */
        void SetFileWriterForTests(FileWriter Writer);

        /**
         * @brief Switches to another identity's file (account switch, 1.7.3): the current snapshot
         *        becomes empty and the epoch is bumped. Call LoadFromDisk() next for a warm start.
         *        Waits for a Publish that is writing the previous identity's file, so no write lands
         *        there after Rebind returns.
         *        Listeners are not notified (the engine publishes after loading).
         */
        void Rebind(std::filesystem::path InMetadataFile);

        /** @brief Bumped by every Rebind. */
        std::uint64_t GetEpoch() const;

    private:
        /** Publish without taking WriteMutex (the caller holds it). */
        Result<bool> PublishLocked(LibrarySnapshot Snapshot, std::optional<std::uint64_t> ExpectedEpoch);

        /** metadata.json of the active identity. */
        std::filesystem::path MetadataFile;
        /** Serialises writers (Publish, Update, Rebind, LoadFromDisk) so a read-modify-publish is atomic; held across the disk write. Taken before Mutex. */
        std::mutex WriteMutex;
        /** Guards every member below. */
        mutable std::mutex Mutex;
        /** Current snapshot (never null). */
        std::shared_ptr<const LibrarySnapshot> Current;
        /** Checksum of Current without fetched_at. */
        std::string CurrentChecksum;
        /** Rebind counter. */
        std::uint64_t Epoch = 0;
        /** Listener for published snapshots. */
        UpdatedCallback OnUpdated;
        /** The disk write (WriteFileAtomic by default). */
        FileWriter Writer;
    };

    /** @brief Sync progress for the UI ("Syncing playlists 4/12"). */
    struct SyncProgress {
        /** What is being synced ("liked songs", "playlists", ...). */
        std::string Stage;
        /** Items finished so far. */
        int Done = 0;
        /** Items in this stage (0 if unknown). */
        int Total = 0;
    };

    /** @brief One part of the library a targeted refresh re-fetches (after a mutation, ADR-0171). */
    enum class LibrarySection : std::uint8_t {
        /** One playlist's header and tracks (LibraryTarget::PlaylistId). */
        Playlist,
        /** Which playlists are in the library, their titles and counts (create, delete, save). */
        PlaylistList,
        /** Liked music ("LM"). */
        Liked,
        /** Saved albums. */
        Albums,
        /** Subscribed artists (the Subscriptions tab). */
        Subscriptions,
    };

    /** @brief A targeted refresh: a section, plus the playlist id for LibrarySection::Playlist. */
    struct LibraryTarget {
        /** What to re-fetch. */
        LibrarySection Section = LibrarySection::Liked;
        /** Playlist id without "VL" (LibrarySection::Playlist only). */
        std::string PlaylistId;

        auto operator<=>(const LibraryTarget&) const = default;
    };

    /** @brief What a targeted refresh did. */
    struct RefreshOutcome {
        /** A changed snapshot was published (the server disagreed with the local copy). */
        bool bChanged = false;
        /** More targets this refresh found stale (new or recounted playlists after a list refresh). */
        std::vector<LibraryTarget> FollowUps;
        /** Requests sent. */
        int Requests = 0;
    };

    /**
     * @brief Fetches the library from YTM into a new snapshot, incrementally (plan 5.2).
     *
     * A playlist whose track count and title are unchanged since the previous snapshot is
     * reused without being re-fetched (fewer requests: faster, and kinder to the account's
     * rate limits). Liked songs carry no count in the playlist list, so they are checked with
     * one request (the newest ~100) and spliced onto the old copy when the count adds up;
     * only a change deeper in the list walks every continuation (ADR-0172).
     *
     * RefreshTarget re-fetches one part (a playlist, the playlist list, liked songs, albums or
     * subscriptions) and edits it into the current snapshot (LibraryCacheManager::Update).
     *
     * @note Blocking. Run it on a worker (LibrarySyncScheduler). Honours the stop token between requests.
     */
    class SyncService {
    public:
        using ProgressCallback = std::function<void(const SyncProgress&)>;

        SyncService(ILibrarySource& InSource, LibraryCacheManager& InCache);

        /** @brief Runs one full sync. Returns the number of playlists actually re-fetched. */
        Result<int> RunOnce(const std::stop_token& Token, const ProgressCallback& OnProgress = {});

        /**
         * @brief Re-fetches one part of the library and makes the local copy follow the server.
         * @return What changed; the error of the first failed request (the local copy then stays).
         */
        Result<RefreshOutcome> RefreshTarget(const LibraryTarget& Target, const std::stop_token& Token);

        /** @brief The track count in a library card's subtitle ("Playlist • 1,234 songs" → 1234; 0 if none). */
        static int ListedTrackCount(const std::string& Subtitle);

        /**
         * @brief Splices a playlist's first batch onto an older complete copy: the batch, then the
         *        old tracks after the batch's last track. Used for liked songs, where changes land
         *        at the top.
         * @return The spliced tracks if they account for Head's track count exactly (the old
         *         copy's gap of unlisted tracks kept); nullopt when a full fetch is needed.
         */
        static std::optional<std::vector<Track>> SpliceHead(const Playlist& Head, const Playlist* Old);

    private:
        /** Liked songs: head + splice, else the whole list. Counts requests into Requests. */
        Result<Playlist> FetchLiked(const Playlist* Old, const std::stop_token& Token, int& Requests);
        /** One playlist: the head confirms an unchanged copy, else the whole list. */
        Result<Playlist> FetchPlaylist(const std::string& Id, const Playlist* Old, const std::stop_token& Token, int& Requests);

        /** Where library data comes from. */
        ILibrarySource& Source;
        /** Where snapshots go. */
        LibraryCacheManager& Cache;
    };
} // namespace unsignedhx
