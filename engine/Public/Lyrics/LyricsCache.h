#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Lyrics/Lyrics.h"

namespace unsignedhx::Lyrics {

    /**
     * @brief Disk cache of provider-chain results, one small JSON file per track (8.1.4, ADR-0043).
     *
     * - Lives in `Paths::GetCacheDir()/lyrics` (local, regenerable, never roams).
     * - File name: hex SHA-256 of a fixed label plus the video id, then `.json`. The raw id never
     *   reaches the file system (no traversal, no listing of tracks by name); ids that aren't 11
     *   `[A-Za-z0-9_-]` characters are refused before anything touches the disk.
     * - Each entry keeps the source attribution (Document::Origin and Attribution).
     * - TTL: synced 30 days, unsynced 7 days (a synced version may appear), negative ("nobody has
     *   lyrics") 1 day, so we don't re-ask every provider on every play.
     * - Entries are re-validated on load like network data (sizes, types, times); a bad file is
     *   deleted and counts as a miss.
     *
     * @note Thread-safe: one mutex around all file access.
     */
    class LyricsCache {
    public:
        /** Seconds since the Unix epoch (injectable for tests). */
        using ClockFn = std::function<std::int64_t()>;

        /** Synced documents stay this long. */
        static constexpr std::int64_t SyncedTtlSeconds = 30ll * 24 * 3600;
        /** Unsynced (plain) documents stay this long. */
        static constexpr std::int64_t PlainTtlSeconds = 7ll * 24 * 3600;
        /** "No lyrics anywhere" is remembered this long. */
        static constexpr std::int64_t NegativeTtlSeconds = 24ll * 3600;
        /** Files larger than this are not read. */
        static constexpr std::size_t MaxFileBytes = 4 * 1024 * 1024;
        /** Prune keeps at most this many entries. */
        static constexpr std::size_t DefaultMaxEntries = 5'000;

        /** @brief A cache hit: a document, or a remembered negative result (Doc empty). */
        struct Entry {
            /** The lyrics; nullopt for a negative entry. */
            std::optional<Document> Doc;
            /** When it was stored (Unix seconds). */
            std::int64_t StoredAtUnix = 0;
        };

        /**
         * @param InDirectory Cache folder (created on first store).
         * @param InNow Clock; defaults to the system clock.
         */
        explicit LyricsCache(std::filesystem::path InDirectory, ClockFn InNow = {});

        /**
         * @brief Looks a track up.
         * @return The entry, or nullopt on a miss (absent, expired or invalid); InvalidArgument for a bad id.
         */
        Result<std::optional<Entry>> Load(const std::string& VideoId);

        /**
         * @brief Stores a result (nullopt Doc = negative), replacing any entry. Written atomically.
         * @param Doc The lyrics. OffsetMs is not stored (that's LyricsOffsetStore's job).
         */
        Result<void> Store(const std::string& VideoId, const std::optional<Document>& Doc);

        /** @brief Deletes a track's entry (no error if absent). */
        Result<void> Remove(const std::string& VideoId);

        /** @brief Deletes expired entries, then the oldest beyond MaxEntries. Returns how many were removed. */
        std::size_t Prune(std::size_t MaxEntries = DefaultMaxEntries);

        /** @brief The entry's file name for a valid id ("<64 hex>.json"); empty for an invalid one. */
        static std::string FileNameFor(const std::string& VideoId);

        /** @brief True for an 11-character `[A-Za-z0-9_-]` id. */
        static bool IsValidVideoId(const std::string& VideoId);

        /** @brief Serialises a document (cache format v1). Public for tests. */
        static std::string Serialise(const std::string& VideoId, const std::optional<Document>& Doc, std::int64_t StoredAtUnix);
        /** @brief Reads cache format v1 with every check; nullopt if anything is off. Public for tests. */
        static std::optional<Entry> Deserialise(std::string_view Text, const std::string& ExpectedVideoId);

    private:
        /** Seconds since the epoch, from Now or the system clock. */
        std::int64_t NowUnix() const;

        /** Cache folder. */
        std::filesystem::path Directory;
        /** Clock. */
        ClockFn Now;
        /** Guards all file access. */
        std::mutex Mutex;
    };

} // namespace unsignedhx::Lyrics
