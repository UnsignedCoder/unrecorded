#pragma once

#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <vector>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Lyrics/LyricsCache.h"
#include "engine/Public/Lyrics/LyricsOffsetStore.h"
#include "engine/Public/Lyrics/LyricsProvider.h"

namespace unsignedhx::Lyrics {

    /**
     * @brief The lyrics pipeline behind Engine::GetSyncedLyrics: cache, provider chain, nudge.
     *
     * Get: cache hit → done (no network at all). Miss → Describe the track (the engine's `next`
     * lookup) → run the chain (YTM timed, LRCLIB, YTM plain) → store the result, or a negative
     * result if every provider cleanly had nothing → apply the stored nudge.
     *
     * Two requests for the same track at once share one chain run (the second waits, then reads
     * the cache); different tracks never wait for each other.
     *
     * @note Thread-safe. Get blocks (network); call it from a worker.
     * @see docs/engine/LYRICS.md
     */
    class LyricsService {
    public:
        /** Builds the provider query on a cache miss (title, artist, album, duration, browse id). */
        using DescribeFn = std::function<Result<TrackQuery>(const std::stop_token& Token)>;

        /**
         * @param InCache Disk cache (outlives the service).
         * @param InOffsets Nudge store (outlives the service).
         * @param InChain Providers in order (they outlive the service).
         */
        LyricsService(LyricsCache& InCache, LyricsOffsetStore& InOffsets, std::vector<ILyricsProvider*> InChain);

        /**
         * @brief The best lyrics for a track.
         * @param VideoId 11-character id.
         * @param Describe Called only on a cache miss.
         * @param Token Cancellation.
         * @return The document (VideoId and OffsetMs set), nullopt if no provider has lyrics, or
         *         an error (bad id, describe failed, every provider failed).
         */
        Result<std::optional<Document>> Get(const std::string& VideoId, const DescribeFn& Describe, const std::stop_token& Token);

        /** @brief Saves a nudge (rounded to 50 ms, clamped to ±10 s). Returns the stored value. */
        Result<std::int64_t> SetOffset(const std::string& VideoId, std::int64_t OffsetMs);

        /**
         * @brief Runs providers in order: stops at the first answer ≥ Confidence::AcceptAtOnce,
         *        else returns the best ≥ Confidence::Minimum. Public for tests.
         * @return nullopt if every provider cleanly had nothing; the last error if none answered
         *         and at least one failed (so a network blip isn't cached as "no lyrics").
         */
        static Result<std::optional<ProviderAnswer>> RunChain(const std::vector<ILyricsProvider*>& Chain, const TrackQuery& Query, const std::stop_token& Token);

    private:
        /** Cache. */
        LyricsCache& Cache;
        /** Nudges. */
        LyricsOffsetStore& Offsets;
        /** Providers in order. */
        std::vector<ILyricsProvider*> Chain;
        /** Guards InFlight. */
        std::mutex InFlightMutex;
        /** Signalled when a chain run finishes. */
        std::condition_variable_any InFlightCv;
        /** Video ids whose chain is running. */
        std::set<std::string> InFlight;
        /** Prune the cache once per process, on the first Get. */
        std::once_flag PruneOnce;
    };

} // namespace unsignedhx::Lyrics
