#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "engine/Public/Audio/Fft.h"

namespace unsignedhx {
    class AudioTap;

    /**
     * @brief What the visualizer draws for one display frame (Engine::GetAudioSpectrum, v12).
     *
     * Every value is smoothed (fast attack, slower release) and normalised to 0..1, so a UI can
     * map it straight onto a shader uniform.
     */
    struct AudioSpectrum {
        /** Number of log-spaced bands (40 Hz to 16 kHz). */
        static constexpr std::size_t BandCount = 32;
        /** Band levels, low to high, 0..1 (dB-scaled with a +3 dB/octave tilt so music looks level). */
        std::array<float, BandCount> Bands{};
        /** Loudness of the newest ~23 ms: RMS on a 60 dB scale, 0..1. */
        float Rms = 0.0f;
        /** Absolute peak of the newest ~23 ms, linear 0..1 (full scale = 1). */
        float Peak = 0.0f;
        /** Onset pulse: jumps to 1 on a bass onset, decays over ~0.2 s. */
        float Beat = 0.0f;
        /** True when this frame was computed from fresh audio (native playback, playing). */
        bool bLive = false;
        /**
         * True when the active backend gives the engine PCM at all (native). False on the
         * WebView2 fallback: the UI shows its idle animation and says why.
         */
        bool bPcmAvailable = false;
    };

    /**
     * @brief Turns the newest PCM window into smoothed visualizer levels (docs/engine/AUDIO_PIPELINE.md
     *        "Audio tap").
     *
     * Per call: Hann window → 2048-point FFT (our own Fft) → magnitudes → 32 log-spaced bands
     * (the maximum bin in each band; a band narrower than a bin interpolates at its centre) →
     * dB → 0..1. RMS and peak come from the newest 1024 samples. The beat is a bass onset: the
     * bass bands rising well above their running average, at most about three times a second.
     * Smoothing is one pole per value with separate attack and release time constants, scaled
     * by the real frame interval, so 60 Hz and 144 Hz displays look the same.
     *
     * Runs on the caller's thread at display rate (the UI tick), never on the audio thread.
     * No allocation after construction.
     *
     * @note Not thread-safe: one thread at a time (Engine guards it).
     */
    class SpectrumAnalyzer {
    public:
        /** FFT length: 46 ms at 44.1 kHz, 21.5 Hz per bin. */
        static constexpr std::size_t FftSize = 2048;
        /** Samples for RMS and peak (the newest part of the window). */
        static constexpr std::size_t LevelWindow = 1024;
        /** Lowest band edge. */
        static constexpr float MinHz = 40.0f;
        /** Highest band edge. */
        static constexpr float MaxHz = 16000.0f;

        /** @brief Smoothing time constants, seconds. */
        struct Smoothing {
            /** Rising values. */
            float AttackSeconds = 0.025f;
            /** Falling values. */
            float ReleaseSeconds = 0.25f;
        };

        SpectrumAnalyzer();

        /** @brief Replaces the smoothing (tests, tuning). */
        void SetSmoothing(Smoothing Value) { Tuning = Value; }

        /**
         * @brief Pulls the newest window from the tap and analyses it, or decays when no new
         *        audio arrived since the last call (paused, fallback, tap off).
         * @param Tap The Player's tap.
         * @param DeltaSeconds Time since the previous call (clamped to 1/480..0.1 s).
         * @return The smoothed result (valid until the next call).
         */
        const AudioSpectrum& Update(const AudioTap& Tap, float DeltaSeconds);

        /**
         * @brief Analyses an explicit window (tests; Update(tap) ends here).
         * @param Window The newest FftSize mono samples, oldest first (shorter = zero-padded at the front).
         * @param SampleRate Rate of the samples.
         * @param DeltaSeconds Time since the previous call.
         */
        const AudioSpectrum& Analyze(std::span<const float> Window, float SampleRate, float DeltaSeconds);

        /** @brief No new audio: every value eases toward 0 with the release curve, bLive false. */
        const AudioSpectrum& Decay(float DeltaSeconds);

        /** @brief The last result. */
        const AudioSpectrum& GetCurrent() const { return Current; }
        /** @brief The unsmoothed band levels of the last Analyze (tests). */
        const std::array<float, AudioSpectrum::BandCount>& GetRawBands() const { return RawBands; }
        /** @brief Lower edge of a band in Hz. */
        static float GetBandLowHz(std::size_t Band);
        /** @brief Upper edge of a band in Hz. */
        static float GetBandHighHz(std::size_t Band);
        /** @brief Back to silence (a new track, the tap turned on). */
        void Reset();

    private:
        /** Eases Current toward the raw values of this frame. */
        void Smooth(float DeltaSeconds, float RawRms, float RawPeak);
        /** Rebuilds the band → bin mapping for a new sample rate. */
        void MapBands(float SampleRate);

        Fft Transform{FftSize};
        Smoothing Tuning;
        /** Hann window coefficients. */
        std::vector<float> Hann;
        /** FFT work buffers (no allocation per frame). */
        std::vector<float> Re;
        std::vector<float> Im;
        /** Staging for Update(tap). */
        std::vector<float> Staging;
        /** Per band: first and last bin (inclusive), or the two bins and weight to interpolate. */
        struct BandBins {
            std::uint32_t First = 0;
            std::uint32_t Last = 0;
            /** Interpolated band (narrower than a bin): weight of Last over First at the centre. */
            float Lerp = -1.0f;
            /** +3 dB/octave tilt for this band's centre, dB. */
            float TiltDb = 0.0f;
        };
        std::array<BandBins, AudioSpectrum::BandCount> Bins{};
        /** How many bands, from band 0, form the bass used by the beat detector (a count, not an index). */
        std::size_t BassBands = 6;
        float MappedRate = 0.0f;

        std::array<float, AudioSpectrum::BandCount> RawBands{};
        AudioSpectrum Current;
        /** Beat detector: running bass average and time since the last onset. */
        float BassAverage = 0.0f;
        float SinceBeatSeconds = 1.0f;
        /** Tap bookkeeping: its write count at the last call, and whether that call was live. */
        std::uint64_t LastWriteCount = 0;
        bool bLastLive = false;
    };
} // namespace unsignedhx
