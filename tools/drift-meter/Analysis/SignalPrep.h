#pragma once
#include <vector>

#include "tools/drift-meter/Analysis/WavFile.h"

namespace unsignedhx {
    /**
     * @brief A mono signal at a known sample rate whose sample 0 is the shared time origin.
     *
     * Both signals handed to the analyzer must start at the same instant (the capture
     * aligns them on one QPC time base; WAV files are assumed to have been started
     * together), so sample N of A and sample N of B describe the same wall-clock moment.
     */
    struct MonoSignal {
        /** Samples, nominally in [-1, 1]. */
        std::vector<float> Samples;
        /** Samples per second. */
        double SampleRate = 0.0;
    };

    /**
     * @brief Turns captured or decoded PCM into the analyzer's working signal.
     *
     * Two steps: average all channels to mono, then resample to the working rate through a
     * Blackman-windowed sinc low-pass evaluated at each fractional output position. The
     * filter both band-limits (cutoff at 45% of the lower of the two rates, so nothing
     * aliases) and handles non-integer ratios such as 44.1 kHz to 8 kHz, which lets A and B
     * come from files at different sample rates.
     *
     * @note Pure computation, no shared state: safe to call from any thread.
     */
    class SignalPrep {
    public:
        /**
         * @brief Averages every channel of each frame into one sample.
         * @param Audio Interleaved input.
         * @return Mono signal at the input rate (empty when the input has no channels).
         */
        static MonoSignal DownmixToMono(const PcmAudio& Audio);

        /**
         * @brief Band-limits and resamples a mono signal.
         * @param Input Signal to convert.
         * @param TargetRate Output rate in Hz (> 0).
         * @return The resampled signal; a copy when the rates already match.
         */
        static MonoSignal Resample(const MonoSignal& Input, double TargetRate);

        /**
         * @brief DownmixToMono followed by Resample.
         * @param Audio Interleaved input.
         * @param TargetRate Working rate in Hz.
         * @return Mono signal at TargetRate.
         */
        static MonoSignal Prepare(const PcmAudio& Audio, double TargetRate);
    };
} // namespace unsignedhx
