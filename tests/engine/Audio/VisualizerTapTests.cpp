#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cmath>
#include <complex>
#include <numbers>
#include <random>
#include <thread>
#include <vector>

#include "tests/common/TestTempDir.h"
#include "engine/Public/Audio/AudioDecoder.h"
#include "engine/Public/Audio/AudioTap.h"
#include "engine/Public/Audio/Fft.h"
#include "engine/Public/Audio/Player.h"
#include "engine/Public/Audio/SpectrumAnalyzer.h"
#include "AacTestFile.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    std::vector<float> Sine(const double Hz, const double Rate, const std::size_t Count, const float Amplitude = 1.0f, const std::size_t Phase = 0) {
        std::vector<float> Out(Count);
        for (std::size_t I = 0; I < Count; ++I) {
            Out[I] = Amplitude * static_cast<float>(std::sin(2.0 * std::numbers::pi * Hz * static_cast<double>(I + Phase) / Rate));
        }
        return Out;
    }

    std::size_t ArgMax(const std::array<float, AudioSpectrum::BandCount>& Bands) {
        return static_cast<std::size_t>(std::distance(Bands.begin(), std::max_element(Bands.begin(), Bands.end())));
    }
} // namespace

// --- Fft ---

TEST(Fft, MatchesANaiveDftOnRandomInput) {
    constexpr std::size_t N = 256;
    std::mt19937 Rng(7);
    std::uniform_real_distribution<float> Dist(-1.0f, 1.0f);
    std::vector<float> Re(N), Im(N);
    for (std::size_t I = 0; I < N; ++I) {
        Re[I] = Dist(Rng);
        Im[I] = Dist(Rng);
    }
    std::vector<std::complex<double>> Expected(N);
    for (std::size_t K = 0; K < N; ++K) {
        for (std::size_t J = 0; J < N; ++J) {
            Expected[K] += std::complex<double>(Re[J], Im[J]) * std::polar(1.0, -2.0 * std::numbers::pi * static_cast<double>(K * J) / N);
        }
    }
    const Fft Transform(N);
    ASSERT_TRUE(Transform.Forward(Re, Im));
    for (std::size_t K = 0; K < N; ++K) {
        EXPECT_NEAR(Re[K], Expected[K].real(), 1e-3) << K;
        EXPECT_NEAR(Im[K], Expected[K].imag(), 1e-3) << K;
    }
}

TEST(Fft, ASinePeaksAtItsBinAndAnImpulseIsFlat) {
    constexpr std::size_t N = 2048;
    const Fft Transform(N);
    // Bin 100 exactly: all energy in bins 100 and N-100, amplitude N/2.
    std::vector<float> Re = Sine(100.0 * 44100.0 / N, 44100.0, N), Im(N, 0.0f);
    ASSERT_TRUE(Transform.Forward(Re, Im));
    for (std::size_t K = 1; K < N / 2; ++K) {
        const float Magnitude = std::hypot(Re[K], Im[K]);
        if (K == 100) {
            EXPECT_NEAR(Magnitude, N / 2.0, 0.5);
        } else {
            EXPECT_LT(Magnitude, 0.05) << K;
        }
    }
    std::vector<float> Impulse(N, 0.0f), Zero(N, 0.0f);
    Impulse[0] = 1.0f;
    ASSERT_TRUE(Transform.Forward(Impulse, Zero));
    for (std::size_t K = 0; K < N; ++K) {
        EXPECT_NEAR(Impulse[K], 1.0f, 1e-5f);
        EXPECT_NEAR(Zero[K], 0.0f, 1e-5f);
    }
}

TEST(Fft, RoundsTheSizeUpAndRefusesWrongSpans) {
    const Fft Transform(1000);
    EXPECT_EQ(Transform.GetSize(), 1024u);
    std::vector<float> Re(1000), Im(1000);
    EXPECT_FALSE(Transform.Forward(Re, Im));
}

// --- SpectrumAnalyzer ---

TEST(SpectrumAnalyzer, BandsAreLogSpacedFrom40HzTo16kHz) {
    EXPECT_NEAR(SpectrumAnalyzer::GetBandLowHz(0), 40.0f, 0.01f);
    EXPECT_NEAR(SpectrumAnalyzer::GetBandHighHz(AudioSpectrum::BandCount - 1), 16000.0f, 1.0f);
    const float Ratio = SpectrumAnalyzer::GetBandHighHz(0) / SpectrumAnalyzer::GetBandLowHz(0);
    for (std::size_t B = 1; B < AudioSpectrum::BandCount; ++B) {
        EXPECT_NEAR(SpectrumAnalyzer::GetBandHighHz(B) / SpectrumAnalyzer::GetBandLowHz(B), Ratio, 1e-3f);
    }
}

TEST(SpectrumAnalyzer, ASineLightsTheBandItIsIn) {
    for (const float Rate : {44100.0f, 48000.0f}) {
        for (const std::size_t Band : {4u, 8u, 12u, 16u, 20u, 24u, 28u, 31u}) {
            const double Hz = std::sqrt(SpectrumAnalyzer::GetBandLowHz(Band) * SpectrumAnalyzer::GetBandHighHz(Band));
            SpectrumAnalyzer A;
            A.Analyze(Sine(Hz, Rate, SpectrumAnalyzer::FftSize, 0.5f), Rate, 1.0f / 60.0f);
            EXPECT_EQ(ArgMax(A.GetRawBands()), Band) << Hz << " Hz at " << Rate;
            EXPECT_GT(A.GetRawBands()[Band], 0.8f) << Hz << " Hz at " << Rate;
            // Far bands stay dark (Hann sidelobes are below -31 dB).
            for (std::size_t Other = 0; Other < AudioSpectrum::BandCount; ++Other) {
                if (Other + 3 < Band || Other > Band + 3) {
                    EXPECT_LT(A.GetRawBands()[Other], 0.55f) << "band " << Other << " for " << Hz << " Hz";
                }
            }
        }
    }
}

TEST(SpectrumAnalyzer, LevelsFollowLoudness) {
    SpectrumAnalyzer A;
    A.SetSmoothing({.AttackSeconds = 0.0f, .ReleaseSeconds = 0.0f}); // raw values
    A.Analyze(std::vector<float>(SpectrumAnalyzer::FftSize, 0.0f), 44100.0f, 1.0f / 60.0f);
    EXPECT_FLOAT_EQ(A.GetCurrent().Rms, 0.0f);
    EXPECT_FLOAT_EQ(A.GetCurrent().Peak, 0.0f);
    for (const float Band : A.GetCurrent().Bands) {
        EXPECT_FLOAT_EQ(Band, 0.0f);
    }
    A.Analyze(Sine(1000.0, 44100.0, SpectrumAnalyzer::FftSize, 1.0f), 44100.0f, 1.0f / 60.0f);
    EXPECT_NEAR(A.GetCurrent().Peak, 1.0f, 0.01f);
    EXPECT_NEAR(A.GetCurrent().Rms, 1.0f - 3.0f / 60.0f, 0.01f); // a sine's RMS is -3 dB
    const float Loud = A.GetCurrent().Rms;
    A.Analyze(Sine(1000.0, 44100.0, SpectrumAnalyzer::FftSize, 0.01f), 44100.0f, 1.0f / 60.0f);
    EXPECT_NEAR(A.GetCurrent().Rms, Loud - 40.0f / 60.0f, 0.01f); // -40 dB
    EXPECT_NEAR(A.GetCurrent().Peak, 0.01f, 0.001f);
}

TEST(SpectrumAnalyzer, SmoothingAttacksFastAndReleasesSlowly) {
    SpectrumAnalyzer A; // default: 25 ms attack, 250 ms release
    const std::vector<float> Tone = Sine(1000.0, 44100.0, SpectrumAnalyzer::FftSize, 0.5f);
    A.Analyze(Tone, 44100.0f, 1.0f / 60.0f);
    const std::size_t Lit = ArgMax(A.GetRawBands());
    const float Target = A.GetRawBands()[Lit];
    // Attack: within 100 ms (6 frames) the band is within 5% of the raw level, and it never overshoots.
    float Previous = A.GetCurrent().Bands[Lit];
    for (int Frame = 0; Frame < 5; ++Frame) {
        A.Analyze(Tone, 44100.0f, 1.0f / 60.0f);
        EXPECT_GE(A.GetCurrent().Bands[Lit], Previous);
        EXPECT_LE(A.GetCurrent().Bands[Lit], Target + 1e-6f);
        Previous = A.GetCurrent().Bands[Lit];
    }
    EXPECT_GT(A.GetCurrent().Bands[Lit], Target * 0.95f);
    // Release: 100 ms of silence leaves well over half, and it falls monotonically to 0.
    const std::vector<float> Silence(SpectrumAnalyzer::FftSize, 0.0f);
    for (int Frame = 0; Frame < 6; ++Frame) {
        A.Analyze(Silence, 44100.0f, 1.0f / 60.0f);
        EXPECT_LT(A.GetCurrent().Bands[Lit], Previous);
        Previous = A.GetCurrent().Bands[Lit];
    }
    EXPECT_GT(A.GetCurrent().Bands[Lit], Target * 0.6f);
    for (int Frame = 0; Frame < 180; ++Frame) {
        A.Decay(1.0f / 60.0f);
    }
    EXPECT_LT(A.GetCurrent().Bands[Lit], 0.001f);
    EXPECT_FALSE(A.GetCurrent().bLive);
}

TEST(SpectrumAnalyzer, SmoothingIsFrameRateIndependent) {
    SpectrumAnalyzer At60;
    SpectrumAnalyzer At144;
    const std::vector<float> Tone = Sine(1000.0, 44100.0, SpectrumAnalyzer::FftSize, 0.5f);
    for (int Frame = 0; Frame < 6; ++Frame) {
        At60.Analyze(Tone, 44100.0f, 1.0f / 60.0f);
    }
    for (int Frame = 0; Frame < 144 / 10; ++Frame) {
        At144.Analyze(Tone, 44100.0f, 1.0f / 144.0f);
    }
    const std::size_t Lit = ArgMax(At60.GetRawBands());
    EXPECT_NEAR(At60.GetCurrent().Bands[Lit], At144.GetCurrent().Bands[Lit], 0.02f); // both after 100 ms
}

TEST(SpectrumAnalyzer, BeatFiresOnABassOnsetNotOnASteadyTone) {
    SpectrumAnalyzer A;
    const std::vector<float> Silence(SpectrumAnalyzer::FftSize, 0.0f);
    for (int Frame = 0; Frame < 30; ++Frame) {
        A.Analyze(Silence, 44100.0f, 1.0f / 60.0f);
    }
    EXPECT_LT(A.GetCurrent().Beat, 0.01f);
    const std::vector<float> Kick = Sine(60.0, 44100.0, SpectrumAnalyzer::FftSize, 0.8f);
    A.Analyze(Kick, 44100.0f, 1.0f / 60.0f);
    EXPECT_FLOAT_EQ(A.GetCurrent().Beat, 1.0f);
    // The same bass held: decays and doesn't fire again (the average catches up).
    float Max = 0.0f;
    for (int Frame = 0; Frame < 120; ++Frame) {
        A.Analyze(Kick, 44100.0f, 1.0f / 60.0f);
        if (Frame > 30) {
            Max = std::max(Max, A.GetCurrent().Beat);
        }
    }
    EXPECT_LT(Max, 0.2f);
    // A treble onset is not a beat.
    SpectrumAnalyzer B;
    for (int Frame = 0; Frame < 30; ++Frame) {
        B.Analyze(Silence, 44100.0f, 1.0f / 60.0f);
    }
    B.Analyze(Sine(5000.0, 44100.0, SpectrumAnalyzer::FftSize, 0.8f), 44100.0f, 1.0f / 60.0f);
    EXPECT_LT(B.GetCurrent().Beat, 0.01f);
}

// The per-frame cost on the UI thread (docs/PERFORMANCE.md "Visualizer"): copy from the tap,
// window, FFT, bands, smoothing. Printed, with a loose bound so a debug build under load passes.
TEST(SpectrumAnalyzer, CostPerFrame) {
    AudioTap Tap;
    Tap.SetSampleRate(44100);
    const std::vector<float> Tone = Sine(1000.0, 44100.0, 512, 0.5f);
    SpectrumAnalyzer A;
    constexpr int Frames = 2000;
    std::chrono::steady_clock::duration Reading{};
    std::chrono::steady_clock::duration Analysing{};
    std::vector<float> Window(SpectrumAnalyzer::FftSize);
    for (int Frame = 0; Frame < Frames; ++Frame) {
        Tap.Push(Tone.data(), Tone.size(), 1); // new audio every frame, as while playing (the audio thread's part, not timed)
        const auto T0 = std::chrono::steady_clock::now();
        std::uint64_t Count = 0;
        Tap.ReadLatest(Window.data(), Window.size(), Count);
        const auto T1 = std::chrono::steady_clock::now();
        A.Analyze(Window, 44100.0f, 1.0f / 60.0f);
        Analysing += std::chrono::steady_clock::now() - T1;
        Reading += T1 - T0;
    }
    const double ReadUs = std::chrono::duration<double, std::micro>(Reading).count() / Frames;
    const double AnalyseUs = std::chrono::duration<double, std::micro>(Analysing).count() / Frames;
    std::printf("Per frame: tap copy %.1f us + analysis %.1f us = %.1f us\n", ReadUs, AnalyseUs, ReadUs + AnalyseUs);
    EXPECT_LT(ReadUs + AnalyseUs, 5000.0);

    // The audio thread's share: one 10 ms stereo callback block downmixed into the tap.
    const std::vector<float> Block(441 * 2, 0.25f);
    const auto PushStart = std::chrono::steady_clock::now();
    constexpr int Blocks = 20000;
    for (int I = 0; I < Blocks; ++I) {
        Tap.Push(Block.data(), 441, 2);
    }
    const double PushUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - PushStart).count() / Blocks;
    std::printf("Audio thread: %.2f us per 10 ms stereo block (%.3f %% of the block's real time)\n", PushUs, PushUs / 100.0);
}

// --- AudioTap ---

TEST(AudioTap, WrapsAroundAndKeepsTheNewestSamples) {
    AudioTap Tap;
    std::vector<float> Ramp(1000);
    std::size_t Next = 0;
    // 3.5 times the capacity in odd-sized pushes: the ring wraps several times.
    while (Next < AudioTap::Capacity * 7 / 2) {
        for (float& V : Ramp) {
            V = static_cast<float>(Next++);
        }
        Tap.Push(Ramp.data(), Ramp.size(), 1);
    }
    std::vector<float> Out(2048);
    std::uint64_t Count = 0;
    ASSERT_TRUE(Tap.ReadLatest(Out.data(), Out.size(), Count));
    EXPECT_EQ(Count, Next);
    for (std::size_t I = 0; I < Out.size(); ++I) {
        EXPECT_EQ(Out[I], static_cast<float>(Next - Out.size() + I)) << I;
    }
    // The whole ring is readable, one more is not.
    std::vector<float> All(AudioTap::Capacity + 1);
    EXPECT_TRUE(Tap.ReadLatest(All.data(), AudioTap::Capacity, Count));
    EXPECT_EQ(All[0], static_cast<float>(Next - AudioTap::Capacity));
    EXPECT_FALSE(Tap.ReadLatest(All.data(), AudioTap::Capacity + 1, Count));
}

TEST(AudioTap, RefusesWindowsLongerThanWhatWasPushedAndKeepsAPushLargerThanTheRing) {
    AudioTap Tap;
    std::vector<float> Out(2048);
    std::uint64_t Count = 99;
    EXPECT_FALSE(Tap.ReadLatest(Out.data(), Out.size(), Count));
    EXPECT_EQ(Count, 0u);
    std::vector<float> Huge(AudioTap::Capacity * 2 + 5);
    for (std::size_t I = 0; I < Huge.size(); ++I) {
        Huge[I] = static_cast<float>(I);
    }
    Tap.Push(Huge.data(), Huge.size(), 1);
    ASSERT_TRUE(Tap.ReadLatest(Out.data(), Out.size(), Count));
    EXPECT_EQ(Count, AudioTap::Capacity); // only the newest Capacity frames are kept
    EXPECT_EQ(Out.back(), static_cast<float>(Huge.size() - 1));
}

TEST(AudioTap, DownmixesToTheChannelMean) {
    AudioTap Tap;
    const std::vector<float> Stereo = {1.0f, -1.0f, 0.5f, 0.5f, 0.25f, 0.75f};
    Tap.Push(Stereo.data(), 3, 2);
    std::vector<float> Out(3);
    std::uint64_t Count = 0;
    ASSERT_TRUE(Tap.ReadLatest(Out.data(), 3, Count));
    EXPECT_FLOAT_EQ(Out[0], 0.0f);
    EXPECT_FLOAT_EQ(Out[1], 0.5f);
    EXPECT_FLOAT_EQ(Out[2], 0.5f);
}

// An overrun (the producer lapping a copy) must be reported, never returned as data: every read
// that says OK is a contiguous run of the producer's ramp. Repeated, as concurrency tests are.
TEST(AudioTap, ConcurrentReadsAreNeverTornAndOverrunsAreReported) {
    for (int Repeat = 0; Repeat < 20; ++Repeat) {
        AudioTap Tap;
        std::atomic<bool> bStop{false};
        std::jthread Producer([&] {
            std::vector<float> Block(480);
            std::uint64_t Next = 0;
            while (!bStop.load()) {
                for (float& V : Block) {
                    // Exact in a float up to 2^24; wrap well before.
                    V = static_cast<float>(Next++ % 4000000);
                }
                Tap.Push(Block.data(), Block.size(), 1);
            }
        });
        // Start reading once the ring is full (before that every read is refused for being short).
        while (Tap.GetWriteCount() < AudioTap::Capacity) {
            std::this_thread::yield();
        }
        std::vector<float> Out(AudioTap::Capacity);
        int Good = 0;
        int Reported = 0;
        for (int Read = 0; Read < 2000; ++Read) {
            // The whole ring: a producer running flat out laps it often.
            std::uint64_t Count = 0;
            if (!Tap.ReadLatest(Out.data(), Out.size(), Count)) {
                Reported += Count >= Out.size() ? 1 : 0;
                continue;
            }
            ++Good;
            for (std::size_t I = 1; I < Out.size(); ++I) {
                const float Expected = Out[I - 1] + 1.0f;
                if (Out[I] != Expected && !(Out[I] == 0.0f && Out[I - 1] == 3999999.0f)) {
                    FAIL() << "torn read accepted at " << I << ": " << Out[I - 1] << " then " << Out[I];
                }
            }
        }
        bStop.store(true);
        EXPECT_EQ(Good + Reported, 2000); // every read either verified or reported as an overrun
    }
}

TEST(SpectrumAnalyzer, UpdateFromTheTapDecaysWithoutNewAudioAndDropsStaleSamples) {
    AudioTap Tap;
    Tap.SetSampleRate(44100);
    SpectrumAnalyzer A;
    EXPECT_FALSE(A.Update(Tap, 1.0f / 60.0f).bLive); // nothing pushed yet
    const std::vector<float> Tone = Sine(1000.0, 44100.0, SpectrumAnalyzer::FftSize * 2, 0.5f);
    Tap.Push(Tone.data(), Tone.size(), 1);
    EXPECT_TRUE(A.Update(Tap, 1.0f / 60.0f).bLive);
    const std::size_t Lit = ArgMax(A.GetRawBands());
    EXPECT_GT(A.GetRawBands()[Lit], 0.5f);
    // No new samples (paused): not live, decaying.
    const float Before = A.GetCurrent().Bands[Lit];
    EXPECT_FALSE(A.Update(Tap, 1.0f / 60.0f).bLive);
    EXPECT_LT(A.GetCurrent().Bands[Lit], Before);
    // Resuming with only a few new (silent) samples: the old tone must not be analysed again.
    const std::vector<float> Quiet(256, 0.0f);
    Tap.Push(Quiet.data(), Quiet.size(), 1);
    EXPECT_TRUE(A.Update(Tap, 1.0f / 60.0f).bLive);
    EXPECT_FLOAT_EQ(A.GetRawBands()[Lit], 0.0f);
}

// --- Player integration ---

namespace {
    std::unique_ptr<IAudioDecoder> ToneDecoder() {
        const auto Path = Testing::TestTempDir("ytm-audio-tests") / "tone_3000.m4a";
        if (!std::filesystem::exists(Path)) {
            std::filesystem::create_directories(Path.parent_path());
            Testing::WriteSineM4a(Path, 3.0, 440.0, 660.0);
        }
        auto D = CreateMediaFoundationDecoder(std::make_shared<FileByteSource>(Path));
        return D ? std::move(*D) : nullptr;
    }
} // namespace

TEST(AudioTap, PlayerFeedsItOnlyWhileEnabledAndBeforeTheVolume) {
    Player P(PlayerOptions{.bNullOutput = true});
    ASSERT_TRUE(P.Load(ToneDecoder()));
    P.SetVolume(0.0f); // muted output: the visualizer must still see the music
    P.Play();
    std::this_thread::sleep_for(300ms);
    EXPECT_EQ(P.GetAudioTap().GetWriteCount(), 0u) << "the tap copies only when enabled";

    P.GetAudioTap().SetEnabled(true);
    std::this_thread::sleep_for(300ms);
    const std::uint64_t Written = P.GetAudioTap().GetWriteCount();
    EXPECT_GT(Written, SpectrumAnalyzer::FftSize);
    EXPECT_EQ(P.GetAudioTap().GetSampleRate(), 44100u);

    SpectrumAnalyzer A;
    A.SetSmoothing({.AttackSeconds = 0.0f, .ReleaseSeconds = 0.0f});
    ASSERT_TRUE(A.Update(P.GetAudioTap(), 1.0f / 60.0f).bLive);
    // The tone is 440 Hz left + 660 Hz right: the brightest band is at (or, through the window's
    // main lobe, next to) the band of one of them.
    const auto BandOf = [](const float Hz) {
        std::size_t B = 0;
        while (B + 1 < AudioSpectrum::BandCount && SpectrumAnalyzer::GetBandHighHz(B) <= Hz) {
            ++B;
        }
        return B;
    };
    const std::size_t Lit = ArgMax(A.GetRawBands());
    const auto Near = [Lit](const std::size_t B) { return Lit + 1 >= B && Lit <= B + 1; };
    EXPECT_TRUE(Near(BandOf(440.0f)) || Near(BandOf(660.0f))) << "band " << Lit;
    EXPECT_GT(A.GetCurrent().Rms, 0.3f);

    P.GetAudioTap().SetEnabled(false);
    std::this_thread::sleep_for(50ms);
    const std::uint64_t Frozen = P.GetAudioTap().GetWriteCount();
    std::this_thread::sleep_for(200ms);
    EXPECT_EQ(P.GetAudioTap().GetWriteCount(), Frozen);
    P.Stop();
}
