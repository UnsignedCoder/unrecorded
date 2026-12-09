#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace unsignedhx {
    /**
     * @brief The output limiter behind volume and loudness gain (plan 4.6, ADR-0235).
     *
     * Loudness normalisation boosts quiet tracks by up to +6 dB, so a peak that sat at -3 dBFS
     * would reach +3 dBFS and clip in the device. The limiter keeps every output sample at or
     * under Ceiling (-0.1 dBFS) without changing the waveform's shape: one gain for all channels
     * of a frame (the stereo image holds), which drops at once when a frame would pass the
     * ceiling (instant attack, so nothing ever overshoots) and recovers along an exponential
     * release (100 ms by default), so there is no pumping on every sample the way a hard clip
     * would distort. No look-ahead: a delay line would shift the position clock the lyrics and
     * the Jam read (ADR-0235 has the trade-off). Below the ceiling it is transparent: audio that
     * never reaches -0.1 dBFS leaves it bit-identical to the plain gain multiply. Non-finite
     * input (a NaN or Inf sample, a non-finite gain) comes out as silence, never as NaN or Inf.
     *
     * Real-time safe: Process() only touches three floats of state; no allocation, locks or
     * logging. Prepare() and Reset() are for the thread that owns the callback's setup (Load,
     * before the device starts) or the callback itself.
     *
     * @note Not thread-safe: the audio callback is its only user once playback runs.
     */
    class PeakLimiter {
    public:
        /** -0.1 dBFS: just under full scale, so the device never gets a sample of 1.0 or more. */
        static constexpr float DefaultCeiling = 0.98855309f;
        /** Release time constant. */
        static constexpr float DefaultReleaseMs = 100.0f;

        /**
         * @brief Sets the release for a sample rate and resets the envelope.
         * @param SampleRate Device rate in Hz (0 is treated as 44100).
         * @param ReleaseMs Time for the gain to recover about 63% of the way back to 1.
         * @param InCeiling Largest output magnitude (linear, clamped to 0.01..1).
         */
        void Prepare(const std::uint32_t SampleRate, const float ReleaseMs = DefaultReleaseMs, const float InCeiling = DefaultCeiling) {
            const double Rate = SampleRate > 0 ? static_cast<double>(SampleRate) : 44100.0;
            const double ReleaseSamples = std::max(1.0, static_cast<double>(ReleaseMs) / 1000.0 * Rate);
            ReleaseCoef = static_cast<float>(std::exp(-1.0 / ReleaseSamples));
            Ceiling = std::clamp(InCeiling, 0.01f, 1.0f);
            Envelope = 1.0f;
        }

        /** @brief Forgets the gain reduction (seek, new track): the next frame starts at unity. */
        void Reset() { Envelope = 1.0f; }

        /**
         * @brief Multiplies interleaved Samples by Gain and limits them to the ceiling, in place.
         * @param Samples Frames × Channels interleaved floats.
         * @param Frames Frame count.
         * @param Channels Channels per frame (at least 1).
         * @param Gain Linear gain applied before limiting (volume × loudness).
         */
        void Process(float* Samples, const std::size_t Frames, const std::uint32_t Channels, float Gain) {
            const std::size_t Ch = Channels > 0 ? Channels : 1;
            // A non-finite gain would turn every sample into NaN (Inf x 0, NaN x anything): mute instead.
            if (!std::isfinite(Gain)) {
                Gain = 0.0f;
            }
            const float AbsGain = std::fabs(Gain);
            for (std::size_t F = 0; F < Frames; ++F) {
                float* Frame = Samples + F * Ch;
                float Peak = 0.0f;
                for (std::size_t C = 0; C < Ch; ++C) {
                    // NaN or Inf from upstream becomes silence before peak detection: std::max
                    // ignores a NaN (which would then pass through untouched), and an Inf would
                    // drive the gain to 0 and then Inf x 0 to NaN. A device handed NaN or Inf can
                    // emit full-scale noise (ADR-0235, R-06/R-07).
                    if (!std::isfinite(Frame[C])) {
                        Frame[C] = 0.0f;
                    }
                    Peak = std::max(Peak, std::fabs(Frame[C]));
                }
                Peak *= AbsGain;
                // The gain that puts this frame exactly on the ceiling (1 when it is under it).
                const float Target = Peak > Ceiling ? Ceiling / Peak : 1.0f;
                if (Target < Envelope) {
                    Envelope = Target; // attack: at once, so this frame is already under the ceiling
                } else {
                    Envelope = Target + (Envelope - Target) * ReleaseCoef; // release: never above Target
                }
                const float Applied = Gain * Envelope;
                for (std::size_t C = 0; C < Ch; ++C) {
                    Frame[C] *= Applied;
                }
            }
        }

        /** @brief Current gain reduction as a linear factor (1 = not limiting). */
        float GetEnvelope() const { return Envelope; }
        /** @brief The ceiling in use (linear). */
        float GetCeiling() const { return Ceiling; }

    private:
        /** Largest output magnitude. */
        float Ceiling = DefaultCeiling;
        /** Per-sample release factor: exp(-1 / release samples). */
        float ReleaseCoef = 0.99977f;
        /** Gain the limiter applies on top of Gain (≤ 1). */
        float Envelope = 1.0f;
    };
} // namespace unsignedhx
