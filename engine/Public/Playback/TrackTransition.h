#pragma once
#include <chrono>
#include <cstdint>

namespace unsignedhx {
    /**
     * @brief What the playback controller does about the next track while one plays (ADR-0247).
     *
     * Everything but Preload means the tracks switch the ordinary way: the current one ends,
     * then the next one loads (a short gap).
     */
    enum class TransitionPlan : std::uint8_t {
        /** Gapless is off and crossfade is 0. */
        Disabled,
        /** A Jam is on: the room decides what plays next and when, for every listener at once. */
        JamActive,
        /** The current track plays on a backend that can't mix (the YouTube web player fallback). */
        NotNative,
        /** Nothing follows (end of the queue with repeat off). */
        NothingNext,
        /** The next track would play on the fallback, or can't play (offline and not downloaded). */
        NextNotNative,
        /** The track's length isn't known yet. */
        UnknownDuration,
        /** More than PreloadLead() of the track is left. */
        TooEarly,
        /** Resolve and open the next track now, and queue it in the player. */
        Preload,
    };

    /** @brief Readable name for logs. */
    const char* TransitionPlanName(TransitionPlan Plan);

    /** @brief Everything PlanTransition looks at, read by the controller on its worker. */
    struct TransitionInputs {
        bool bGapless = true;
        std::chrono::milliseconds Crossfade{0};
        /** False during a Jam (PlaybackController::SetAutoAdvance). */
        bool bAutoAdvance = true;
        /** The active backend can queue a next track (native). */
        bool bActiveSupportsTransitions = false;
        /** The queue has a next item (QueueModel::PeekNext). */
        bool bHasNext = false;
        /** The next item is in the encrypted audio cache (plays natively, online or not). */
        bool bNextCached = false;
        bool bOnline = true;
        /** The startup backend choice is native (else an uncached next track streams on the fallback). */
        bool bNativeChoice = true;
        std::chrono::milliseconds Position{0};
        std::chrono::milliseconds Duration{0};
    };

    /** @brief How long before the end the next track is resolved: 15 s plus the fade. */
    constexpr std::chrono::milliseconds PreloadLead(const std::chrono::milliseconds Crossfade) {
        return std::chrono::milliseconds{15'000} + Crossfade;
    }

    /** @brief Decides whether to pre-load the next track now. Pure; the rules are in docs/engine/AUDIO_PIPELINE.md. */
    TransitionPlan PlanTransition(const TransitionInputs& In);
} // namespace unsignedhx
