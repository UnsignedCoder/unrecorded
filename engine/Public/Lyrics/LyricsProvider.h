#pragma once

#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Lyrics/Lyrics.h"

namespace unsignedhx::Lyrics {

    /** @brief What a provider is asked about: one track, as YouTube Music describes it. */
    struct TrackQuery {
        /** 11-character video id. */
        std::string VideoId;
        /** Track title. */
        std::string Title;
        /** First (main) artist. */
        std::string Artist;
        /** Album name; may be empty (singles, videos). */
        std::string Album;
        /** Track length in ms; 0 if unknown. */
        std::int64_t DurationMs = 0;
        /** YouTube Music lyrics page (`MPLYt…`, from `next`); empty if YTM has no lyrics. */
        std::string LyricsBrowseId;
    };

    /**
     * @brief How sure a provider is that its answer is this track's lyrics (0..100).
     *
     * The chain stops at the first answer at or above AcceptAtOnce; otherwise it keeps the best
     * answer at or above Minimum and tries the next provider. Anything under Minimum is dropped
     * (a wrong song's lyrics are worse than none).
     * @see docs/engine/LYRICS.md (Confidence scale)
     */
    namespace Confidence {
        /** YouTube Music's own timed lyrics for this exact video. */
        inline constexpr int YtmTimed = 100;
        /** LRCLIB `/api/get` synced hit (server matched title, artist, album and duration). */
        inline constexpr int LrclibExactSynced = 90;
        /** LRCLIB `/api/search` synced hit with equal title and artist and duration within tolerance. */
        inline constexpr int LrclibSearchSynced = 80;
        /** LRCLIB search synced hit whose title only contains (or is contained in) ours. */
        inline constexpr int LrclibSearchLooseSynced = 60;
        /** YouTube Music plain lyrics: the right track, but unsynced. */
        inline constexpr int YtmPlain = 50;
        /** LRCLIB plain (unsynced) lyrics from `/api/get`. */
        inline constexpr int LrclibPlain = 45;
        /** LRCLIB plain lyrics from a search. */
        inline constexpr int LrclibSearchPlain = 40;
        /** Taken at once: the chain stops here. */
        inline constexpr int AcceptAtOnce = 70;
        /** Below this an answer is discarded. */
        inline constexpr int Minimum = 40;
    } // namespace Confidence

    /** @brief A provider's answer: a document (VideoId, Origin and Attribution set) and its confidence. */
    struct ProviderAnswer {
        /** The lyrics. */
        Document Doc;
        /** 0..100, see Confidence. */
        int Confidence = 0;
    };

    /**
     * @brief One lyrics source in the provider chain (plan 8.1).
     *
     * @note Fetch blocks (network); it runs on an engine worker and must honour the stop token.
     *       Providers are shared across workers, so Fetch must be thread-safe.
     */
    class ILyricsProvider {
    public:
        virtual ~ILyricsProvider() = default;

        /** @brief Short name for logs ("ytm-timed", "lrclib", "ytm-plain"). */
        virtual const char* GetName() const = 0;

        /**
         * @brief Looks the track up.
         * @param Query The track.
         * @param Token Cancellation.
         * @return The answer; nullopt when the source cleanly has nothing (remembered as a
         *         negative result); an error for a failure worth retrying later (network, 5xx).
         */
        virtual Result<std::optional<ProviderAnswer>> Fetch(const TrackQuery& Query, const std::stop_token& Token) = 0;
    };

} // namespace unsignedhx::Lyrics
