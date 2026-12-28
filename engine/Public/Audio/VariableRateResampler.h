#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace unsignedhx {
    /**
     * @brief Streaming variable-rate resampler (cubic Hermite) for small playback-rate
     *        adjustments, e.g. the Jam drift controller's ±2% (doc §10.2).
     *
     * Rate > 1 consumes source faster (catch up), < 1 slower. Pitch shifts with the rate:
     * at ±2% it's inaudible to most listeners, as the Jam design notes. Real-time safe:
     * all buffers are sized up front and Process() never allocates.
     *
     * Usage per audio callback: `Produced = R.Process(Pull, Out, Frames, Rate);` where
     * `Pull(float* Dst, std::size_t MaxFrames) -> std::size_t FramesRead` reads source.
     * GetConsumedFrames() is what the position clock should advance by (media time).
     */
    class VariableRateResampler {
    public:
        /**
         * @param InChannels Interleaved channel count.
         * @param MaxFramesPerCall Largest Out request per call (the Player passes ResamplerBlockFrames and splits device requests into blocks).
         */
        VariableRateResampler(std::size_t InChannels, std::size_t MaxFramesPerCall)
            : Channels(InChannels),
              Source((MaxFramesPerCall * 2 + History + 8) * InChannels, 0.0f) {}

        /** @brief Discards history (seek/flush). */
        void Reset() {
            Phase = 0.0;
            Buffered = 0;
            bPrimed = false;
            LastConsumed = 0;
        }

        /** @brief Source frames consumed by the most recent Process() call. */
        std::size_t GetConsumedFrames() const { return LastConsumed; }

        /**
         * @brief Produces up to Frames output frames at Rate.
         * @return Frames produced (less than requested when the source runs dry, or when the request exceeds MaxFramesPerCall).
         */
        template <typename PullFn>
        std::size_t Process(PullFn&& Pull, float* Out, const std::size_t Frames, double Rate) {
            Rate = std::clamp(Rate, 0.5, 2.0);
            LastConsumed = 0;
            if (!bPrimed) {
                // Seed History frames of leading context (silence before the first sample).
                std::fill(Source.begin(), Source.begin() + static_cast<std::ptrdiff_t>(History * Channels), 0.0f);
                Buffered = History;
                Phase = static_cast<double>(History - 1);
                bPrimed = true;
            }
            // Source frames needed: positions up to Phase + Frames*Rate, plus 2 frames of lookahead.
            const auto Needed = static_cast<std::size_t>(std::ceil(Phase + static_cast<double>(Frames) * Rate)) + 3;
            const std::size_t Capacity = Source.size() / Channels;
            const std::size_t Want = std::min(Needed, Capacity);
            if (Buffered < Want) {
                Buffered += Pull(Source.data() + Buffered * Channels, Want - Buffered);
            }

            std::size_t Produced = 0;
            for (; Produced < Frames; ++Produced) {
                const auto Index = static_cast<std::size_t>(Phase);
                if (Index + 2 >= Buffered) {
                    break; // source ran dry
                }
                const float T = static_cast<float>(Phase - static_cast<double>(Index));
                for (std::size_t C = 0; C < Channels; ++C) {
                    const float Y0 = Source[(Index - 1) * Channels + C];
                    const float Y1 = Source[Index * Channels + C];
                    const float Y2 = Source[(Index + 1) * Channels + C];
                    const float Y3 = Source[(Index + 2) * Channels + C];
                    // Catmull-Rom / cubic Hermite interpolation
                    const float A = -0.5f * Y0 + 1.5f * Y1 - 1.5f * Y2 + 0.5f * Y3;
                    const float B = Y0 - 2.5f * Y1 + 2.0f * Y2 - 0.5f * Y3;
                    const float Cc = -0.5f * Y0 + 0.5f * Y2;
                    Out[Produced * Channels + C] = ((A * T + B) * T + Cc) * T + Y1;
                }
                Phase += Rate;
            }

            // Drop fully consumed frames, keeping one frame of history before the read head.
            const auto Head = static_cast<std::size_t>(Phase);
            const std::size_t Drop = Head > 1 ? std::min(Head - 1, Buffered) : 0;
            if (Drop > 0) {
                std::copy(Source.begin() + static_cast<std::ptrdiff_t>(Drop * Channels),
                          Source.begin() + static_cast<std::ptrdiff_t>(Buffered * Channels), Source.begin());
                Buffered -= Drop;
                Phase -= static_cast<double>(Drop);
                LastConsumed = Drop;
            }
            return Produced;
        }

    private:
        static constexpr std::size_t History = 2;
        std::size_t Channels;
        std::vector<float> Source;   ///< Interleaved source frames, [0, Buffered)
        std::size_t Buffered = 0;
        double Phase = 0.0;          ///< Fractional read position in Source (frames)
        bool bPrimed = false;
        std::size_t LastConsumed = 0;
    };
} // namespace unsignedhx
