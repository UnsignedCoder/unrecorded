#pragma once
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx {
    /** @brief An album page as it was last fetched, and when (API v19). */
    struct CachedAlbum {
        /** The album as parsed (every track, the shelves under them). */
        Album Value;
        /** When it was fetched (ms since the Unix epoch). */
        std::int64_t SavedAtMs = 0;
    };

    /** @brief An artist page as it was last fetched, and when (API v19). */
    struct CachedArtist {
        /** The artist as parsed (header and shelves). */
        Artist Value;
        /** When it was fetched (ms since the Unix epoch). */
        std::int64_t SavedAtMs = 0;
    };

    /**
     * @brief The last album and artist pages opened, in memory and on disk, per account identity
     *        (ADR-0211). The shelf pages' PageCache (ADR-0181), for the detail pages.
     *
     * Album and artist pages open from here with no skeleton and are refreshed in the background
     * (stale-while-revalidate, docs/ui/QT_UI.md). One JSON file per identity,
     * `cache/details<suffix>.json` (the suffix of `metadata<suffix>.json`), separate from the
     * shelf pages so Home's startup read stays as small as it was. Rebind() switches files and
     * drops the memory copy; nothing of the previous identity survives a switch.
     *
     * **Bounded.** At most MaxAlbums albums and MaxArtists artists, MaxFileBytes on disk, and no
     * single page over MaxEntryBytes; the least recently fetched go first.
     *
     * **Untrusted on load.** Versioned and validated like the page cache: size checked before
     * reading, depth-limited parse, exact entry shape, counts bounded, every field read
     * type-checked (AlbumFromJson, ArtistFromJson). Anything else is a miss, never a crash.
     * Entries hold what InnerTube showed (titles, art URLs, ids, the tracks' feedback tokens, the
     * subscribe button's params). Cookies and SAPISID never reach this class.
     *
     * **Writes** are atomic (WriteFileAtomic) and serialised by WriteMutex; Put runs on engine
     * workers, never on the GUI thread.
     *
     * @note Thread-safe: Mutex guards Path, Albums, Artists, Epoch and bLoadPending; WriteMutex
     *       serialises file writes.
     * @see docs/engine/CACHE_AND_ENCRYPTION.md, docs/SECURITY.md (page cache)
     */
    class DetailPageCache {
    public:
        /** File format version; anything else is ignored. */
        static constexpr int FormatVersion = 1;
        /** Albums kept per identity. */
        static constexpr std::size_t MaxAlbums = 48;
        /** Artists kept per identity. */
        static constexpr std::size_t MaxArtists = 24;
        /** Largest file written (and read). */
        static constexpr std::size_t MaxFileBytes = 4 * 1024 * 1024;
        /** Largest single album or artist kept. */
        static constexpr std::size_t MaxEntryBytes = 512 * 1024;
        /** Longest id accepted. */
        static constexpr std::size_t MaxIdBytes = 256;

        DetailPageCache() = default;

        /** @brief Points the cache at File and loads it (blocking I/O). @return Entries loaded. */
        std::size_t Rebind(std::filesystem::path File);
        /** @brief Rebind's first half, for startup: readers wait for FinishLoad. @return The epoch. */
        std::uint64_t BeginRebind(std::filesystem::path File);
        /** @brief Reads the file bound by BeginRebind (a worker) and releases waiting readers. @return Entries loaded. */
        std::size_t FinishLoad(std::uint64_t ForEpoch);

        /** @brief The cached album, or nullopt (waits for a pending startup load, at most 2 s). */
        std::optional<CachedAlbum> GetAlbum(const std::string& BrowseId) const;
        /** @brief The cached artist, or nullopt (waits for a pending startup load, at most 2 s). */
        std::optional<CachedArtist> GetArtist(const std::string& ChannelId) const;
        /** @brief The binding generation; a Put with an older one is dropped. */
        std::uint64_t GetEpoch() const;

        /** @brief Stores an album and writes the file (engine workers). @return True if stored. */
        bool PutAlbum(const Album& Value, std::int64_t NowMs, std::uint64_t ExpectedEpoch);
        /** @brief Stores an artist and writes the file (engine workers). @return True if stored. */
        bool PutArtist(const Artist& Value, std::int64_t NowMs, std::uint64_t ExpectedEpoch);
        /**
         * @brief A subscribe made in the app: the cached copy says so too, keeping its stamp (so
         *        it is still refreshed on schedule). No-op if the artist isn't cached.
         */
        void PatchArtistSubscribed(const std::string& ChannelId, bool bSubscribed);

        /** @brief Forgets everything and deletes the bound file (sign-in, sign-out). */
        void Clear();
        /** @brief Albums held. */
        std::size_t AlbumCount() const;
        /** @brief Artists held. */
        std::size_t ArtistCount() const;

        /** @brief What a parsed file holds (public for tests and fuzzing). */
        struct Contents {
            /** By browse id. */
            std::map<std::string, CachedAlbum> Albums;
            /** By channel id. */
            std::map<std::string, CachedArtist> Artists;
        };
        /** @brief Parses a file's text; an error for anything not exactly the expected shape. */
        static Result<Contents> Parse(std::string_view Text);

    private:
        /** Writes Snapshot to File (WriteMutex held). */
        static Result<void> Write(const std::filesystem::path& File, const Contents& Snapshot);
        /** Applies Change to the entries under Mutex (if the epoch still matches) and writes the file. */
        template <typename F>
        bool Update(std::uint64_t ExpectedEpoch, F&& Change);
        /** Waits for a pending startup load (Mutex held). @return False on timeout. */
        bool WaitLoaded(std::unique_lock<std::mutex>& Lock) const;

        /** Guards Path, Entries, Epoch and bLoadPending. */
        mutable std::mutex Mutex;
        /** Signalled when a pending load finishes (or is superseded). */
        mutable std::condition_variable LoadDone;
        /** Serialises file writes (taken before Mutex). */
        std::mutex WriteMutex;
        /** The bound identity's file (empty = memory only). */
        std::filesystem::path Path;
        /** The albums and artists held. */
        Contents Entries;
        /** The binding generation (bumped by every Rebind and Clear). */
        std::uint64_t Epoch = 0;
        /** BeginRebind ran and its FinishLoad hasn't yet. */
        bool bLoadPending = false;
    };
} // namespace unsignedhx
