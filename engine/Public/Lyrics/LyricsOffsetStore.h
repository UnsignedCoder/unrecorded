#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>

#include "engine/Public/Core/Result.h"

namespace unsignedhx::Lyrics {

    /**
     * @brief The user's per-track lyrics nudge, persisted (8.2.3, ADR-0043).
     *
     * One small JSON file in the roaming data folder (`lyrics_offsets.json`), not in the lyrics
     * cache: clearing the cache or a TTL refresh never loses a nudge. Keys are a hash of the video
     * id (like the cache), values are milliseconds (positive = lyrics later), always a multiple of
     * StepMs within ±MaxOffsetMs. 0 removes the entry.
     *
     * @note Thread-safe. Loaded lazily on first use; every Set rewrites the file atomically.
     */
    class LyricsOffsetStore {
    public:
        /** Nudge granularity. */
        static constexpr std::int64_t StepMs = 50;
        /** Largest nudge either way. */
        static constexpr std::int64_t MaxOffsetMs = 10'000;
        /** Most tracks remembered; past this, new nudges are refused (existing ones still change). */
        static constexpr std::size_t MaxEntries = 10'000;

        /** @param InFile The store file. */
        explicit LyricsOffsetStore(std::filesystem::path InFile);

        /** @brief The nudge for a track (0 if none or the id is invalid). */
        std::int64_t Get(const std::string& VideoId);

        /**
         * @brief Sets and saves a track's nudge.
         * @return The stored value (rounded to StepMs, clamped); InvalidArgument for a bad id.
         */
        Result<std::int64_t> Set(const std::string& VideoId, std::int64_t OffsetMs);

        /** @brief Rounds to the nearest StepMs and clamps to ±MaxOffsetMs. */
        static std::int64_t Normalise(std::int64_t OffsetMs);

    private:
        /** Reads the file once. Caller holds Mutex. */
        void EnsureLoaded();

        /** Store file. */
        std::filesystem::path File;
        /** Guards Offsets and bLoaded. */
        std::mutex Mutex;
        /** Hashed id -> nudge. */
        std::map<std::string, std::int64_t> Offsets;
        /** True once the file was read. */
        bool bLoaded = false;
    };

} // namespace unsignedhx::Lyrics
