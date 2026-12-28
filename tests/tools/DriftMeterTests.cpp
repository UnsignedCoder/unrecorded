#include <gtest/gtest.h>

#include <algorithm>
#include <array>

#include <cmath>
#include <complex>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <numbers>
#include <random>
#include <string>
#include <vector>

#include "tools/drift-meter/Analysis/DriftAnalyzer.h"
#include "tools/drift-meter/Analysis/DriftReportFormatter.h"
#include "tools/drift-meter/Analysis/Fft.h"
#include "tools/drift-meter/Analysis/SignalPrep.h"
#include "tools/drift-meter/Analysis/WavFile.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;

namespace {
    /** @brief Seeded white noise in [-Amplitude, Amplitude]. */
    std::vector<float> WhiteNoise(const std::size_t Count, const std::uint32_t Seed, const float Amplitude = 0.5F) {
        std::mt19937 Rng(Seed);
        std::uniform_real_distribution<float> Dist(-Amplitude, Amplitude);
        std::vector<float> Out(Count);
        for (float& Sample : Out) {
            Sample = Dist(Rng);
        }
        return Out;
    }

    /** @brief Pink-ish noise (Paul Kellet's economy filter over white noise). */
    std::vector<float> PinkNoise(const std::size_t Count, const std::uint32_t Seed) {
        const std::vector<float> White = WhiteNoise(Count, Seed, 1.0F);
        std::vector<float> Out(Count);
        double B0 = 0.0;
        double B1 = 0.0;
        double B2 = 0.0;
        for (std::size_t I = 0; I < Count; ++I) {
            B0 = 0.99765 * B0 + White[I] * 0.0990460;
            B1 = 0.96300 * B1 + White[I] * 0.2965164;
            B2 = 0.57000 * B2 + White[I] * 1.0526913;
            Out[I] = static_cast<float>((B0 + B1 + B2 + White[I] * 0.1848) * 0.12);
        }
        return Out;
    }

    /** @brief Gates a signal into bursts: random 200-600 ms on, 100-300 ms off. */
    void GateIntoBursts(std::vector<float>& Samples, const double Rate, const std::uint32_t Seed) {
        std::mt19937 Rng(Seed);
        std::uniform_real_distribution<double> On(0.2, 0.6);
        std::uniform_real_distribution<double> Off(0.1, 0.3);
        std::size_t I = 0;
        while (I < Samples.size()) {
            I += static_cast<std::size_t>(On(Rng) * Rate);
            const std::size_t End = std::min(Samples.size(), I + static_cast<std::size_t>(Off(Rng) * Rate));
            for (; I < End; ++I) {
                Samples[I] = 0.0F;
            }
        }
    }

    /**
     * @brief A music-like signal that can be evaluated at any real time, so fractional and
     *        time-varying delays are exact: three voices of random pentatonic notes with
     *        harmonics and an attack/decay/release envelope, plus noise-like percussion hits.
     */
    class MusicLike {
    public:
        /** @brief Generates note sequences covering [0, DurationSec]. */
        MusicLike(const double DurationSec, const std::uint32_t Seed) {
            std::mt19937 Rng(Seed);
            std::uniform_real_distribution<double> Length(0.12, 0.45);
            std::uniform_int_distribution<int> Degree(0, 14);
            std::uniform_real_distribution<double> Loudness(0.4, 1.0);
            constexpr std::array<int, 5> Pentatonic{0, 2, 4, 7, 9};
            for (int Voice = 0; Voice < 3; ++Voice) {
                std::vector<Note> Notes;
                double T = -0.5;
                while (T < DurationSec + 0.5) {
                    const int D = Degree(Rng);
                    const int Semitone = Pentatonic[static_cast<std::size_t>(D % 5)] + 12 * (D / 5) + 12 * Voice;
                    const double Dur = Length(Rng);
                    Notes.push_back({T, Dur, 110.0 * std::pow(2.0, Semitone / 12.0), Loudness(Rng) * 0.2});
                    T += Dur;
                }
                Voices.push_back(std::move(Notes));
            }
            // A percussion voice: short noise-like hits (16 random partials each), as in real
            // mixes. Without it, sustained pentatonic tones can be nearly periodic over a window.
            std::uniform_real_distribution<double> Gap(0.1, 0.4);
            std::uniform_real_distribution<double> Partial(900.0, 3400.0);
            std::uniform_real_distribution<double> Phase(0.0, 2.0 * std::numbers::pi);
            for (double T = -0.5; T < DurationSec + 0.5; T += Gap(Rng)) {
                Hit NewHit{T, Loudness(Rng) * 0.08, {}, {}};
                for (std::size_t P = 0; P < NewHit.Frequency.size(); ++P) {
                    NewHit.Frequency[P] = Partial(Rng);
                    NewHit.Phase[P] = Phase(Rng);
                }
                Hits.push_back(NewHit);
            }
        }

        /** @brief Signal value at time T (seconds). */
        double Evaluate(const double T) const {
            double Sum = 0.0;
            for (const std::vector<Note>& Notes : Voices) {
                // Notes are contiguous: binary search the one containing T.
                auto It = std::upper_bound(Notes.begin(), Notes.end(), T, [](const double Time, const Note& N) { return Time < N.Start; });
                if (It == Notes.begin()) {
                    continue;
                }
                const Note& N = *(It - 1);
                const double Local = T - N.Start;
                if (Local > N.Duration) {
                    continue;
                }
                const double Attack = std::min(1.0, Local / 0.005);
                const double Release = std::min(1.0, (N.Duration - Local) / 0.005);
                const double Envelope = Attack * Release * std::exp(-Local / 0.15) * N.Amplitude;
                for (int H = 1; H <= 4; ++H) {
                    if (N.Frequency * H > 3400.0) {
                        break;
                    }
                    Sum += Envelope / H * std::sin(2.0 * std::numbers::pi * N.Frequency * H * Local);
                }
            }
            auto HitIt = std::upper_bound(Hits.begin(), Hits.end(), T, [](const double Time, const Hit& H) { return Time < H.Start; });
            if (HitIt != Hits.begin()) {
                const Hit& H = *(HitIt - 1);
                const double Local = T - H.Start;
                if (Local < 0.08) {
                    const double Envelope = std::min(1.0, Local / 0.001) * std::exp(-Local / 0.02) * H.Amplitude;
                    for (std::size_t P = 0; P < H.Frequency.size(); ++P) {
                        Sum += Envelope * std::sin(2.0 * std::numbers::pi * H.Frequency[P] * Local + H.Phase[P]);
                    }
                }
            }
            return Sum;
        }

        /** @brief Samples the signal at Rate for Count samples, delayed by DelaySec(t) (A(t) = s(t - delay)). */
        template <typename DelayFn>
        std::vector<float> Render(const double Rate, const std::size_t Count, DelayFn DelaySec) const {
            std::vector<float> Out(Count);
            for (std::size_t I = 0; I < Count; ++I) {
                const double T = static_cast<double>(I) / Rate;
                Out[I] = static_cast<float>(Evaluate(T - DelaySec(T)));
            }
            return Out;
        }

    private:
        /** One note. */
        struct Note {
            /** Start (s). */
            double Start;
            /** Length (s). */
            double Duration;
            /** Fundamental (Hz). */
            double Frequency;
            /** Peak amplitude. */
            double Amplitude;
        };
        /** One percussion hit. */
        struct Hit {
            /** Start (s). */
            double Start;
            /** Peak amplitude. */
            double Amplitude;
            /** Partial frequencies (Hz). */
            std::array<double, 16> Frequency;
            /** Partial start phases (rad). */
            std::array<double, 16> Phase;
        };
        /** Per-voice contiguous note lists. */
        std::vector<std::vector<Note>> Voices;
        /** Percussion hits in start order. */
        std::vector<Hit> Hits;
    };

    /** @brief B = base, A = base delayed by DelaySamples (A[n] = base[n - D]); both Count long. */
    std::pair<MonoSignal, MonoSignal> DelayedPair(const std::vector<float>& Base, const double Rate, const std::ptrdiff_t DelaySamples,
                                                  const std::size_t Count) {
        // Base must hold Count + 2 x |max delay| samples; the pair starts Pad samples in.
        const std::ptrdiff_t Pad = (static_cast<std::ptrdiff_t>(Base.size()) - static_cast<std::ptrdiff_t>(Count)) / 2;
        MonoSignal A{std::vector<float>(Count), Rate};
        MonoSignal B{std::vector<float>(Count), Rate};
        for (std::size_t I = 0; I < Count; ++I) {
            const std::ptrdiff_t N = static_cast<std::ptrdiff_t>(I) + Pad;
            B.Samples[I] = Base[static_cast<std::size_t>(N)];
            A.Samples[I] = Base[static_cast<std::size_t>(N - DelaySamples)];
        }
        return {A, B};
    }

    /** @brief Every window accepted and within Tolerance of Expected. */
    void ExpectAllWindowsNear(const DriftReport& Report, const double ExpectedMs, const double ToleranceMs) {
        ASSERT_FALSE(Report.Windows.empty());
        for (const WindowResult& Window : Report.Windows) {
            EXPECT_EQ(Window.Verdict, WindowVerdict::Accepted) << "t=" << Window.TimeSec << " " << WindowVerdictToString(Window.Verdict);
            EXPECT_NEAR(Window.LagMs, ExpectedMs, ToleranceMs) << "t=" << Window.TimeSec;
        }
        EXPECT_EQ(Report.Summary.AcceptedCount, Report.Windows.size());
        EXPECT_NEAR(Report.Summary.MeanLagMs, ExpectedMs, ToleranceMs);
    }

    /** @brief A unique scratch directory under the system temp folder, removed on destruction. */
    struct ScratchDir {
        /** The directory. */
        std::filesystem::path Path;

        /** @brief Creates the directory. */
        ScratchDir() {
            std::random_device Device;
            Path = Testing::TestTempDir("ytm-drift-meter-tests-" + std::to_string(Device()));
            std::filesystem::create_directories(Path);
        }
        /** @brief Removes the directory and everything in it (best effort). */
        ~ScratchDir() {
            std::error_code Ec;
            std::filesystem::remove_all(Path, Ec);
        }
        ScratchDir(const ScratchDir&) = delete;
        ScratchDir& operator=(const ScratchDir&) = delete;
    };

    /** @brief Builds a WAV image by hand: header fields, extra chunks, data bytes. */
    std::vector<std::uint8_t> HandmadeWav(const std::vector<std::uint8_t>& Fmt, const std::vector<std::uint8_t>& Data, const bool bOddListChunk) {
        std::vector<std::uint8_t> Out = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E'};
        const auto Put32 = [&Out](const std::uint32_t V) {
            for (unsigned S = 0; S < 32; S += 8) {
                Out.push_back(static_cast<std::uint8_t>((V >> S) & 0xFFU));
            }
        };
        Out.insert(Out.end(), {'f', 'm', 't', ' '});
        Put32(static_cast<std::uint32_t>(Fmt.size()));
        Out.insert(Out.end(), Fmt.begin(), Fmt.end());
        if (bOddListChunk) {
            Out.insert(Out.end(), {'L', 'I', 'S', 'T'});
            Put32(3);
            Out.insert(Out.end(), {'a', 'b', 'c', 0}); // 3 bytes + pad byte
        }
        Out.insert(Out.end(), {'d', 'a', 't', 'a'});
        Put32(static_cast<std::uint32_t>(Data.size()));
        Out.insert(Out.end(), Data.begin(), Data.end());
        const auto RiffSize = static_cast<std::uint32_t>(Out.size() - 8);
        for (unsigned S = 0; S < 4; ++S) {
            Out[4 + S] = static_cast<std::uint8_t>((RiffSize >> (8 * S)) & 0xFFU);
        }
        return Out;
    }

    /** @brief fmt chunk body (16 bytes) for a plain format tag. */
    std::vector<std::uint8_t> FmtBody(const std::uint16_t Tag, const std::uint16_t Channels, const std::uint32_t Rate, const std::uint16_t Bits) {
        const auto Align = static_cast<std::uint16_t>(Channels * Bits / 8);
        const std::uint32_t ByteRate = Rate * Align;
        return {static_cast<std::uint8_t>(Tag & 0xFF), static_cast<std::uint8_t>(Tag >> 8), static_cast<std::uint8_t>(Channels), 0,
                static_cast<std::uint8_t>(Rate & 0xFF), static_cast<std::uint8_t>((Rate >> 8) & 0xFF), static_cast<std::uint8_t>((Rate >> 16) & 0xFF),
                static_cast<std::uint8_t>(Rate >> 24), static_cast<std::uint8_t>(ByteRate & 0xFF), static_cast<std::uint8_t>((ByteRate >> 8) & 0xFF),
                static_cast<std::uint8_t>((ByteRate >> 16) & 0xFF), static_cast<std::uint8_t>(ByteRate >> 24), static_cast<std::uint8_t>(Align), 0,
                static_cast<std::uint8_t>(Bits), 0};
    }
} // namespace

// --- FFT ---

TEST(DriftMeterFft, ForwardInverseRoundTripAndKnownBins) {
    const Fft Transform(64);
    ASSERT_TRUE(Transform.IsValid());
    std::vector<std::complex<double>> Data(64);
    for (std::size_t I = 0; I < Data.size(); ++I) {
        Data[I] = std::cos(2.0 * std::numbers::pi * 5.0 * static_cast<double>(I) / 64.0);
    }
    const auto Original = Data;
    Transform.Forward(Data);
    // A cosine at bin 5 puts N/2 into bins 5 and 59 and nothing elsewhere.
    for (std::size_t K = 0; K < Data.size(); ++K) {
        const double Expected = (K == 5 || K == 59) ? 32.0 : 0.0;
        EXPECT_NEAR(std::abs(Data[K]), Expected, 1e-9) << K;
    }
    Transform.Inverse(Data);
    for (std::size_t I = 0; I < Data.size(); ++I) {
        EXPECT_NEAR(Data[I].real(), Original[I].real(), 1e-12);
        EXPECT_NEAR(Data[I].imag(), 0.0, 1e-12);
    }
}

TEST(DriftMeterFft, RejectsNonPowerOfTwoAndRoundsUp) {
    EXPECT_FALSE(Fft(48).IsValid());
    EXPECT_FALSE(Fft(1).IsValid());
    EXPECT_EQ(Fft::NextPowerOfTwo(32000), 32768U);
    EXPECT_EQ(Fft::NextPowerOfTwo(32768), 32768U);
    EXPECT_EQ(Fft::NextPowerOfTwo(0), 2U);
}

// --- Signal preparation ---

TEST(DriftMeterSignalPrep, DownmixAveragesChannels) {
    PcmAudio Stereo;
    Stereo.SampleRate = 8000;
    Stereo.Channels = 2;
    Stereo.Interleaved = {1.0F, 0.0F, 0.5F, -0.5F, -1.0F, -1.0F};
    const MonoSignal Mono = SignalPrep::DownmixToMono(Stereo);
    ASSERT_EQ(Mono.Samples.size(), 3U);
    EXPECT_FLOAT_EQ(Mono.Samples[0], 0.5F);
    EXPECT_FLOAT_EQ(Mono.Samples[1], 0.0F);
    EXPECT_FLOAT_EQ(Mono.Samples[2], -1.0F);
}

TEST(DriftMeterSignalPrep, ResampleKeepsInBandToneAndRemovesAlias) {
    constexpr double SourceRate = 48000.0;
    MonoSignal InBand{std::vector<float>(48000), SourceRate};
    MonoSignal OutOfBand{std::vector<float>(48000), SourceRate};
    for (std::size_t I = 0; I < InBand.Samples.size(); ++I) {
        const double T = static_cast<double>(I) / SourceRate;
        InBand.Samples[I] = static_cast<float>(std::sin(2.0 * std::numbers::pi * 1000.0 * T));
        OutOfBand.Samples[I] = static_cast<float>(std::sin(2.0 * std::numbers::pi * 6000.0 * T)); // above the 4 kHz output Nyquist
    }
    const MonoSignal Down = SignalPrep::Resample(InBand, 8000.0);
    const MonoSignal Alias = SignalPrep::Resample(OutOfBand, 8000.0);
    ASSERT_EQ(Down.Samples.size(), 8000U);
    double MaxError = 0.0;
    double AliasPeak = 0.0;
    for (std::size_t N = 100; N < 7900; ++N) {
        const double Expected = std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(N) / 8000.0);
        MaxError = std::max(MaxError, std::abs(Down.Samples[N] - Expected));
        AliasPeak = std::max(AliasPeak, static_cast<double>(std::abs(Alias.Samples[N])));
    }
    EXPECT_LT(MaxError, 0.01);
    EXPECT_LT(AliasPeak, 0.01);
}

// --- Drift analysis: known delays ---

TEST(DriftMeterAnalyzer, WhiteNoiseRecoversKnownDelays) {
    constexpr double Rate = 48000.0;
    const std::vector<float> Base = WhiteNoise(static_cast<std::size_t>(Rate * 9), 1);
    for (const double DelayMs : {0.0, 37.0, -120.0, 480.0}) {
        const auto DelaySamples = static_cast<std::ptrdiff_t>(std::llround(DelayMs * Rate / 1000.0));
        const auto [A, B] = DelayedPair(Base, Rate, DelaySamples, static_cast<std::size_t>(Rate * 7));
        auto Report = DriftAnalyzer::Analyze(A, B, DriftOptions{});
        ASSERT_TRUE(Report) << Report.error().Message;
        SCOPED_TRACE(DelayMs);
        ExpectAllWindowsNear(*Report, DelayMs, 0.1);
        EXPECT_GT(Report->Windows.front().PeakCorrelation, 0.95);
        EXPECT_GT(Report->Windows.front().PeakRatio, 3.0);
    }
}

TEST(DriftMeterAnalyzer, PinkNoiseBurstsWithNoiseAndDifferentGains) {
    constexpr double Rate = 48000.0;
    std::vector<float> Base = PinkNoise(static_cast<std::size_t>(Rate * 10), 2);
    GateIntoBursts(Base, Rate, 3);
    const auto [CleanA, CleanB] = DelayedPair(Base, Rate, static_cast<std::ptrdiff_t>(-0.120 * Rate), static_cast<std::size_t>(Rate * 8));
    // A is much quieter, and both get independent hiss at roughly 10 dB below the signal.
    MonoSignal A = CleanA;
    MonoSignal B = CleanB;
    const std::vector<float> HissA = WhiteNoise(A.Samples.size(), 4, 0.05F);
    const std::vector<float> HissB = WhiteNoise(B.Samples.size(), 5, 0.05F);
    for (std::size_t I = 0; I < A.Samples.size(); ++I) {
        A.Samples[I] = 0.25F * (A.Samples[I] + HissA[I]);
        B.Samples[I] = 1.0F * (B.Samples[I] + HissB[I]);
    }
    auto Report = DriftAnalyzer::Analyze(A, B, DriftOptions{});
    ASSERT_TRUE(Report) << Report.error().Message;
    ExpectAllWindowsNear(*Report, -120.0, 0.25);
}

TEST(DriftMeterAnalyzer, MusicLikeFractionalDelays) {
    const MusicLike Music(12.0, 7);
    constexpr double Rate = 8000.0;
    const auto Count = static_cast<std::size_t>(Rate * 10);
    // Fractions of the 0.125 ms working-rate sample: sub-sample refinement has to find them.
    for (const double DelayMs : {37.0625, -0.04, 480.77, -120.3}) {
        const std::vector<float> B = Music.Render(Rate, Count, [](double) { return 0.0; });
        const std::vector<float> A = Music.Render(Rate, Count, [DelayMs](double) { return DelayMs / 1000.0; });
        auto Report = DriftAnalyzer::Analyze(MonoSignal{A, Rate}, MonoSignal{B, Rate}, DriftOptions{});
        ASSERT_TRUE(Report) << Report.error().Message;
        SCOPED_TRACE(DelayMs);
        ExpectAllWindowsNear(*Report, DelayMs, 0.03);
    }
}

TEST(DriftMeterAnalyzer, PreEmphasisOptionMeasuresTheSameLag) {
    const MusicLike Music(9.0, 8);
    constexpr double Rate = 8000.0;
    const auto Count = static_cast<std::size_t>(Rate * 7);
    const std::vector<float> B = Music.Render(Rate, Count, [](double) { return 0.0; });
    const std::vector<float> A = Music.Render(Rate, Count, [](double) { return -0.2131; });
    DriftOptions Options;
    Options.bPreEmphasis = true;
    auto Report = DriftAnalyzer::Analyze(MonoSignal{A, Rate}, MonoSignal{B, Rate}, Options);
    ASSERT_TRUE(Report) << Report.error().Message;
    ExpectAllWindowsNear(*Report, -213.1, 0.03);
}

TEST(DriftMeterAnalyzer, LinearDriftIsTrackedPerWindow) {
    const MusicLike Music(32.0, 11);
    constexpr double Rate = 8000.0;
    const auto Count = static_cast<std::size_t>(Rate * 30);
    // A starts 5 ms behind and slides to 8 ms behind over 30 s: 100 ppm, an uncorrected guest
    // with a poor clock. Much faster ramps smear a 2 s window (once the lag moves by about a
    // quarter period of a partial inside the window, that partial stops correlating), so a
    // guest mid rate-correction shows up as low-peak windows, not as wrong numbers.
    constexpr double SlopeMsPerSec = 0.1;
    const auto Delay = [](const double T) { return (5.0 + SlopeMsPerSec * T) / 1000.0; };
    const std::vector<float> B = Music.Render(Rate, Count, [](double) { return 0.0; });
    const std::vector<float> A = Music.Render(Rate, Count, Delay);
    auto Report = DriftAnalyzer::Analyze(MonoSignal{A, Rate}, MonoSignal{B, Rate}, DriftOptions{});
    ASSERT_TRUE(Report) << Report.error().Message;
    ASSERT_GE(Report->Windows.size(), 25U);
    for (const WindowResult& Window : Report->Windows) {
        EXPECT_EQ(Window.Verdict, WindowVerdict::Accepted) << "t=" << Window.TimeSec << " peak=" << Window.PeakCorrelation;
        EXPECT_NEAR(Window.LagMs, Delay(Window.TimeSec) * 1000.0, 0.1) << "t=" << Window.TimeSec;
    }
    // Least-squares slope of lag over time recovers the drift rate.
    double MeanT = 0.0;
    double MeanLag = 0.0;
    for (const WindowResult& Window : Report->Windows) {
        MeanT += Window.TimeSec;
        MeanLag += Window.LagMs;
    }
    MeanT /= static_cast<double>(Report->Windows.size());
    MeanLag /= static_cast<double>(Report->Windows.size());
    double Covariance = 0.0;
    double VarianceT = 0.0;
    for (const WindowResult& Window : Report->Windows) {
        Covariance += (Window.TimeSec - MeanT) * (Window.LagMs - MeanLag);
        VarianceT += (Window.TimeSec - MeanT) * (Window.TimeSec - MeanT);
    }
    EXPECT_NEAR(Covariance / VarianceT, SlopeMsPerSec, 0.01);
    // The summary separates the offset (mean ~6.5 ms) from the spread the ramp causes (~0.75 ms).
    EXPECT_NEAR(Report->Summary.MeanLagMs, 6.5, 0.1);
    EXPECT_NEAR(Report->Summary.StdDevLagMs, 0.75, 0.1);
    EXPECT_GT(Report->Summary.AbsMaxMs, Report->Summary.AbsP50Ms);
}

// --- Drift analysis: rejection ---

TEST(DriftMeterAnalyzer, SilenceIsRejected) {
    constexpr double Rate = 8000.0;
    const auto Count = static_cast<std::size_t>(Rate * 8);
    const MonoSignal Silent{std::vector<float>(Count, 0.0F), Rate};
    const MonoSignal Noise{WhiteNoise(Count, 9), Rate};
    for (const auto& [A, B] : {std::pair{&Silent, &Silent}, std::pair{&Noise, &Silent}, std::pair{&Silent, &Noise}}) {
        auto Report = DriftAnalyzer::Analyze(*A, *B, DriftOptions{});
        ASSERT_TRUE(Report);
        ASSERT_FALSE(Report->Windows.empty());
        for (const WindowResult& Window : Report->Windows) {
            EXPECT_EQ(Window.Verdict, WindowVerdict::Silent);
        }
        EXPECT_EQ(Report->Summary.AcceptedCount, 0U);
    }
}

TEST(DriftMeterAnalyzer, SilentStretchOnlyRejectsItsWindows) {
    constexpr double Rate = 8000.0;
    std::vector<float> Base = WhiteNoise(static_cast<std::size_t>(Rate * 14), 10);
    // Silence from 7 s to 11 s of the base (5 s to 9 s of the pair after the 1 s pad).
    std::fill(Base.begin() + static_cast<std::ptrdiff_t>(Rate * 6), Base.begin() + static_cast<std::ptrdiff_t>(Rate * 11), 0.0F);
    const auto [A, B] = DelayedPair(Base, Rate, 80, static_cast<std::size_t>(Rate * 12));
    auto Report = DriftAnalyzer::Analyze(A, B, DriftOptions{});
    ASSERT_TRUE(Report);
    std::size_t SilentCount = 0;
    for (const WindowResult& Window : Report->Windows) {
        if (Window.Verdict == WindowVerdict::Silent) {
            ++SilentCount;
            continue;
        }
        // Windows partly in silence may be accepted; when they are, they must still be right.
        if (Window.Verdict == WindowVerdict::Accepted) {
            EXPECT_NEAR(Window.LagMs, 10.0, 0.1) << Window.TimeSec;
        }
    }
    EXPECT_GE(SilentCount, 1U);
    EXPECT_GE(Report->Summary.AcceptedCount, 3U);
}

TEST(DriftMeterAnalyzer, UnrelatedAudioIsLowPeak) {
    constexpr double Rate = 8000.0;
    const auto Count = static_cast<std::size_t>(Rate * 8);
    auto Report = DriftAnalyzer::Analyze(MonoSignal{WhiteNoise(Count, 20), Rate}, MonoSignal{WhiteNoise(Count, 21), Rate}, DriftOptions{});
    ASSERT_TRUE(Report);
    for (const WindowResult& Window : Report->Windows) {
        EXPECT_NE(Window.Verdict, WindowVerdict::Accepted);
        EXPECT_LT(Window.PeakCorrelation, 0.2);
    }
    EXPECT_EQ(Report->Summary.AcceptedCount, 0U);
}

TEST(DriftMeterAnalyzer, StrictlyRepeatingLoopIsAmbiguous) {
    constexpr double Rate = 8000.0;
    // The same 300 ms of noise looped: lags 300 ms apart match equally well.
    const std::vector<float> Loop = WhiteNoise(static_cast<std::size_t>(Rate * 0.3), 30);
    std::vector<float> Base(static_cast<std::size_t>(Rate * 10));
    for (std::size_t I = 0; I < Base.size(); ++I) {
        Base[I] = Loop[I % Loop.size()];
    }
    const auto [A, B] = DelayedPair(Base, Rate, 400, static_cast<std::size_t>(Rate * 8));
    auto Report = DriftAnalyzer::Analyze(A, B, DriftOptions{});
    ASSERT_TRUE(Report);
    for (const WindowResult& Window : Report->Windows) {
        EXPECT_EQ(Window.Verdict, WindowVerdict::Ambiguous) << Window.TimeSec;
        EXPECT_LT(Window.PeakRatio, 1.2);
    }
}

TEST(DriftMeterAnalyzer, LagBeyondSearchRangeIsNotAccepted) {
    constexpr double Rate = 8000.0;
    const std::vector<float> Base = WhiteNoise(static_cast<std::size_t>(Rate * 12), 40);
    const auto [A, B] = DelayedPair(Base, Rate, static_cast<std::ptrdiff_t>(Rate * 1.5), static_cast<std::size_t>(Rate * 8));
    auto Report = DriftAnalyzer::Analyze(A, B, DriftOptions{});
    ASSERT_TRUE(Report);
    EXPECT_EQ(Report->Summary.AcceptedCount, 0U);
}

TEST(DriftMeterAnalyzer, RejectsBadOptionsAndShortInput) {
    constexpr double Rate = 8000.0;
    const MonoSignal Short{WhiteNoise(static_cast<std::size_t>(Rate * 3), 50), Rate};
    const MonoSignal Long{WhiteNoise(static_cast<std::size_t>(Rate * 8), 51), Rate};
    EXPECT_FALSE(DriftAnalyzer::Analyze(Short, Short, DriftOptions{})); // needs window + 2 x max lag = 4 s
    DriftOptions Bad;
    Bad.WindowMs = 10.0;
    EXPECT_FALSE(DriftAnalyzer::Analyze(Long, Long, Bad));
    Bad = DriftOptions{};
    Bad.HopMs = 0.0;
    EXPECT_FALSE(DriftAnalyzer::Analyze(Long, Long, Bad));
    Bad = DriftOptions{};
    Bad.WorkingRate = 100.0;
    EXPECT_FALSE(DriftAnalyzer::Analyze(Long, Long, Bad));
    EXPECT_FALSE(DriftAnalyzer::Analyze(MonoSignal{}, Long, DriftOptions{}));
}

TEST(DriftMeterAnalyzer, SmallerLagRangeAllowsShortInput) {
    constexpr double Rate = 8000.0;
    const std::vector<float> Base = WhiteNoise(static_cast<std::size_t>(Rate * 4), 52);
    const auto [A, B] = DelayedPair(Base, Rate, -16, static_cast<std::size_t>(Rate * 3));
    DriftOptions Options;
    Options.MaxLagMs = 100.0;
    Options.WindowMs = 1000.0;
    Options.HopMs = 500.0;
    auto Report = DriftAnalyzer::Analyze(A, B, Options);
    ASSERT_TRUE(Report) << Report.error().Message;
    ExpectAllWindowsNear(*Report, -2.0, 0.05);
}

// --- Statistics ---

TEST(DriftMeterStats, PercentileInterpolatesLikeNumpy) {
    EXPECT_DOUBLE_EQ(DriftAnalyzer::Percentile(std::vector<double>{}, 50.0), 0.0);
    EXPECT_DOUBLE_EQ(DriftAnalyzer::Percentile(std::vector<double>{7.0}, 95.0), 7.0);
    EXPECT_DOUBLE_EQ(DriftAnalyzer::Percentile(std::vector<double>{4.0, 1.0, 3.0, 2.0}, 50.0), 2.5);
    std::vector<double> Hundred;
    for (int I = 100; I >= 1; --I) {
        Hundred.push_back(I);
    }
    EXPECT_NEAR(DriftAnalyzer::Percentile(Hundred, 95.0), 95.05, 1e-12);
    EXPECT_NEAR(DriftAnalyzer::Percentile(Hundred, 50.0), 50.5, 1e-12);
    EXPECT_DOUBLE_EQ(DriftAnalyzer::Percentile(Hundred, 0.0), 1.0);
    EXPECT_DOUBLE_EQ(DriftAnalyzer::Percentile(Hundred, 100.0), 100.0);
    EXPECT_DOUBLE_EQ(DriftAnalyzer::Percentile(Hundred, 150.0), 100.0);
}

TEST(DriftMeterStats, SummaryUsesOnlyAcceptedWindowsAndSplitsOffsetFromJitter) {
    std::vector<WindowResult> Windows(5);
    Windows[0].LagMs = 10.0;
    Windows[1].LagMs = -10.0;
    Windows[2].LagMs = 500.0;
    Windows[2].Verdict = WindowVerdict::Ambiguous;
    Windows[3].LagMs = 30.0;
    Windows[4].Verdict = WindowVerdict::Silent;
    const DriftSummary Summary = DriftAnalyzer::Summarize(Windows);
    EXPECT_EQ(Summary.WindowCount, 5U);
    EXPECT_EQ(Summary.AcceptedCount, 3U);
    EXPECT_DOUBLE_EQ(Summary.MeanLagMs, 10.0);
    EXPECT_NEAR(Summary.StdDevLagMs, std::sqrt(800.0 / 3.0), 1e-12);
    EXPECT_DOUBLE_EQ(Summary.MinLagMs, -10.0);
    EXPECT_DOUBLE_EQ(Summary.MaxLagMs, 30.0);
    EXPECT_DOUBLE_EQ(Summary.AbsP50Ms, 10.0);
    EXPECT_DOUBLE_EQ(Summary.AbsP95Ms, 28.0); // |lags| {10, 10, 30}: 10 + 0.9 x 20
    EXPECT_DOUBLE_EQ(Summary.AbsMaxMs, 30.0);
    EXPECT_DOUBLE_EQ(Summary.JitterP95Ms, 20.0);

    const DriftSummary Empty = DriftAnalyzer::Summarize(std::vector<WindowResult>(2, WindowResult{.Verdict = WindowVerdict::LowPeak}));
    EXPECT_EQ(Empty.AcceptedCount, 0U);
    EXPECT_DOUBLE_EQ(Empty.AbsP95Ms, 0.0);
}

// --- WAV files ---

TEST(DriftMeterWav, Pcm16AndFloatRoundTrip) {
    PcmAudio Audio;
    Audio.SampleRate = 44100;
    Audio.Channels = 3;
    Audio.Interleaved = {0.0F, 0.5F, -0.5F, 1.0F, -1.0F, 0.25F, 0.123F, -0.999F, 0.75F};
    for (const WavSampleFormat Format : {WavSampleFormat::Pcm16, WavSampleFormat::Float32}) {
        auto Bytes = WavFile::Encode(Audio, Format);
        ASSERT_TRUE(Bytes);
        auto Decoded = WavFile::Parse(*Bytes);
        ASSERT_TRUE(Decoded) << Decoded.error().Message;
        EXPECT_EQ(Decoded->SampleRate, 44100U);
        EXPECT_EQ(Decoded->Channels, 3);
        ASSERT_EQ(Decoded->Interleaved.size(), Audio.Interleaved.size());
        const float Tolerance = Format == WavSampleFormat::Pcm16 ? 2.0F / 32768.0F : 0.0F;
        for (std::size_t I = 0; I < Audio.Interleaved.size(); ++I) {
            EXPECT_NEAR(Decoded->Interleaved[I], Audio.Interleaved[I], Tolerance) << I;
        }
    }
}

TEST(DriftMeterWav, A16BitFileWritesBackBitIdentical) {
    // Encode scaled by 32767 while Parse divides by 32768: every read-then-write shrank the
    // samples by one part in 32768 and changed the data. Every 16-bit code must survive.
    PcmAudio Audio;
    Audio.SampleRate = 48000;
    Audio.Channels = 1;
    for (int Code = -32768; Code <= 32767; ++Code) {
        Audio.Interleaved.push_back(static_cast<float>(Code) / 32768.0F);
    }
    auto First = WavFile::Encode(Audio, WavSampleFormat::Pcm16);
    ASSERT_TRUE(First);
    auto Decoded = WavFile::Parse(*First);
    ASSERT_TRUE(Decoded);
    EXPECT_EQ(Decoded->Interleaved, Audio.Interleaved) << "decoding gives back the exact codes";
    auto Second = WavFile::Encode(*Decoded, WavSampleFormat::Pcm16);
    ASSERT_TRUE(Second);
    EXPECT_EQ(*Second, *First) << "re-encoding the decoded file changes nothing";

    PcmAudio Edges;
    Edges.SampleRate = 48000;
    Edges.Channels = 1;
    Edges.Interleaved = {1.0F, 2.0F, -1.0F, -2.0F, std::numeric_limits<float>::quiet_NaN()};
    auto EdgeBytes = WavFile::Encode(Edges, WavSampleFormat::Pcm16);
    ASSERT_TRUE(EdgeBytes);
    auto EdgeDecoded = WavFile::Parse(*EdgeBytes);
    ASSERT_TRUE(EdgeDecoded);
    EXPECT_FLOAT_EQ(EdgeDecoded->Interleaved[0], 32767.0F / 32768.0F) << "+1.0 clips to the top code";
    EXPECT_FLOAT_EQ(EdgeDecoded->Interleaved[1], 32767.0F / 32768.0F);
    EXPECT_FLOAT_EQ(EdgeDecoded->Interleaved[2], -1.0F);
    EXPECT_FLOAT_EQ(EdgeDecoded->Interleaved[3], -1.0F);
    EXPECT_FLOAT_EQ(EdgeDecoded->Interleaved[4], 0.0F);
}

TEST(DriftMeterWav, ParsesExtensibleOddChunksAndTruncatedData) {
    // WAVE_FORMAT_EXTENSIBLE wrapping 24-bit PCM, after an odd-sized LIST chunk.
    std::vector<std::uint8_t> Fmt = FmtBody(0xFFFE, 1, 48000, 24);
    Fmt.insert(Fmt.end(), {22, 0, 24, 0, 4, 0, 0, 0, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71});
    const std::vector<std::uint8_t> Data = {0x00, 0x00, 0x40, /* +0.5 */ 0x00, 0x00, 0xC0, /* -0.5 */ 0xFF, 0xFF, 0x7F /* max */};
    auto Parsed = WavFile::Parse(HandmadeWav(Fmt, Data, true));
    ASSERT_TRUE(Parsed) << Parsed.error().Message;
    EXPECT_EQ(Parsed->SampleRate, 48000U);
    ASSERT_EQ(Parsed->Interleaved.size(), 3U);
    EXPECT_FLOAT_EQ(Parsed->Interleaved[0], 0.5F);
    EXPECT_FLOAT_EQ(Parsed->Interleaved[1], -0.5F);
    EXPECT_NEAR(Parsed->Interleaved[2], 1.0F, 1e-6F);

    // A recorder killed mid-write: the data chunk claims more than the file holds.
    std::vector<std::uint8_t> Truncated = HandmadeWav(FmtBody(1, 1, 8000, 16), {0x00, 0x40, 0x00, 0xC0}, false);
    Truncated[Truncated.size() - 8] = 0xFF; // data size low byte: 255 instead of 4
    auto Partial = WavFile::Parse(Truncated);
    ASSERT_TRUE(Partial) << Partial.error().Message;
    ASSERT_EQ(Partial->Interleaved.size(), 2U);
    EXPECT_FLOAT_EQ(Partial->Interleaved[0], 0.5F);
    EXPECT_FLOAT_EQ(Partial->Interleaved[1], -0.5F);
}

TEST(DriftMeterWav, RejectsMalformedFiles) {
    const std::vector<std::uint8_t> Data = {0, 0, 0, 0};
    EXPECT_FALSE(WavFile::Parse(std::vector<std::uint8_t>{'R', 'I', 'F', 'F'}));
    EXPECT_FALSE(WavFile::Parse(std::vector<std::uint8_t>(64, 0)));
    EXPECT_FALSE(WavFile::Parse(HandmadeWav(FmtBody(1, 1, 8000, 8), Data, false)));   // 8-bit unsupported
    EXPECT_FALSE(WavFile::Parse(HandmadeWav(FmtBody(1, 0, 8000, 16), Data, false)));  // no channels
    EXPECT_FALSE(WavFile::Parse(HandmadeWav(FmtBody(1, 1, 0, 16), Data, false)));     // no rate
    EXPECT_FALSE(WavFile::Parse(HandmadeWav(FmtBody(2, 1, 8000, 16), Data, false)));  // ADPCM
    std::vector<std::uint8_t> NoData = HandmadeWav(FmtBody(1, 1, 8000, 16), {}, false);
    NoData.resize(NoData.size() - 8); // drop the data chunk header
    EXPECT_FALSE(WavFile::Parse(NoData));
    EXPECT_FALSE(WavFile::Read(std::filesystem::path("definitely-missing-drift-meter.wav")));
}

TEST(DriftMeterWav, FilesAtDifferentSampleRatesStillAlign) {
    const ScratchDir Scratch;
    const MusicLike Music(11.0, 60);
    // A: 44.1 kHz stereo 16-bit, 37 ms behind. B: 48 kHz mono float.
    PcmAudio A;
    A.SampleRate = 44100;
    A.Channels = 2;
    const std::vector<float> MonoA = Music.Render(44100.0, 44100 * 9, [](double) { return 0.037; });
    for (const float Sample : MonoA) {
        A.Interleaved.push_back(Sample);
        A.Interleaved.push_back(Sample);
    }
    PcmAudio B;
    B.SampleRate = 48000;
    B.Channels = 1;
    B.Interleaved = Music.Render(48000.0, 48000 * 9, [](double) { return 0.0; });
    ASSERT_TRUE(WavFile::Write(Scratch.Path / "a.wav", A, WavSampleFormat::Pcm16));
    ASSERT_TRUE(WavFile::Write(Scratch.Path / "b.wav", B, WavSampleFormat::Float32));

    auto ReadA = WavFile::Read(Scratch.Path / "a.wav");
    auto ReadB = WavFile::Read(Scratch.Path / "b.wav");
    ASSERT_TRUE(ReadA && ReadB);
    EXPECT_EQ(ReadA->SampleRate, 44100U);
    EXPECT_EQ(ReadB->SampleRate, 48000U);
    auto Report = DriftAnalyzer::Analyze(SignalPrep::DownmixToMono(*ReadA), SignalPrep::DownmixToMono(*ReadB), DriftOptions{});
    ASSERT_TRUE(Report) << Report.error().Message;
    ExpectAllWindowsNear(*Report, 37.0, 0.1);
}

// --- Report formatting ---

TEST(DriftMeterReport, JsonAndTableCarryTheSummary) {
    DriftReport Report;
    Report.Windows.resize(2);
    Report.Windows[0].TimeSec = 2.0;
    Report.Windows[0].LagMs = 12.5;
    Report.Windows[0].PeakCorrelation = 0.9;
    Report.Windows[0].PeakRatio = 4.0;
    Report.Windows[1].TimeSec = 3.0;
    Report.Windows[1].Verdict = WindowVerdict::Silent;
    Report.Summary = DriftAnalyzer::Summarize(Report.Windows);
    DriftReportContext Context{"wav", "C:\\a \"x\".wav", "b.wav", {{"a_packets", 3.0}}};

    const std::string Json = DriftReportFormatter::FormatJson(Report, Context);
    EXPECT_NE(Json.find("\"tool\": \"drift-meter\""), std::string::npos);
    EXPECT_NE(Json.find("\"a\": \"C:\\\\a \\\"x\\\".wav\""), std::string::npos);
    EXPECT_NE(Json.find("\"accepted\": 1"), std::string::npos);
    EXPECT_NE(Json.find("\"abs_p95_ms\": 12.500"), std::string::npos);
    EXPECT_NE(Json.find("\"status\": \"silent\""), std::string::npos);
    EXPECT_NE(Json.find("\"a_packets\": 3.000"), std::string::npos);

    const std::string Table = DriftReportFormatter::FormatTable(Report, Context);
    EXPECT_NE(Table.find("1 of 2 windows accepted"), std::string::npos);
    EXPECT_NE(Table.find("+12.50"), std::string::npos);

    EXPECT_EQ(DriftReportFormatter::EscapeJson(std::string("a\nb\x01")), "a\\nb\\u0001");
}
