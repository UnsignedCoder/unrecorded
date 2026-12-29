#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace unsignedhx::Crossfade {
    /** @brief The two gains of an equal-power crossfade at one point of it. */
    struct Gains {
        float Out = 1.0f; ///< the ending track
        float In = 0.0f;  ///< the starting track
    };

    /**
     * @brief Equal-power curve (ADR-0247): Out = cos(p·π/2), In = sin(p·π/2), so Out² + In² = 1
     *        and two uncorrelated songs keep a steady loudness through the fade. p is clamped to
     *        [0, 1]; a non-finite p counts as the end of the fade.
     */
    inline Gains EqualPower(const double Progress) {
        const double P = std::isfinite(Progress) ? std::clamp(Progress, 0.0, 1.0) : 1.0;
        constexpr double HalfPi = 1.5707963267948966;
        return {static_cast<float>(std::cos(P * HalfPi)), static_cast<float>(std::sin(P * HalfPi))};
    }

    /**
     * @brief The fade length actually used: the setting, but never more than half of either
     *        track, so a short song is never mostly overlap (ADR-0247). 0 means a gapless hand-over.
     * @param Requested The setting, in frames.
     * @param CurrentTotal Length of the ending track in frames (0 = unknown: no fade).
     * @param NextTotal Length of the starting track in frames (0 = unknown: only the ending track limits it).
     */
    constexpr std::uint64_t EffectiveFrames(const std::uint64_t Requested, const std::uint64_t CurrentTotal, const std::uint64_t NextTotal) {
        if (Requested == 0 || CurrentTotal == 0) {
            return 0;
        }
        std::uint64_t Frames = std::min(Requested, CurrentTotal / 2);
        if (NextTotal > 0) {
            Frames = std::min(Frames, NextTotal / 2);
        }
        return Frames;
    }
} // namespace unsignedhx::Crossfade
