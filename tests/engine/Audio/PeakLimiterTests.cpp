// PeakLimiter (plan 4.6, ADR-0235): the limiter behind volume and loudness gain.
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <vector>

#include "engine/Public/Audio/PeakLimiter.h"

using namespace unsignedhx;

namespace {
    /** Interleaved stereo sine, Left at Amplitude and Right at Amplitude * RightScale. */
    std::vector<float> Sine(const std::size_t Frames, const float Amplitude, const float RightScale = 1.0f, const double Hz = 1000.0) {
        std::vector<float> Out(Frames * 2);
        for (std::size_t F = 0; F < Frames; ++F) {
            const float S = Amplitude * static_cast<float>(std::sin(2.0 * std::numbers::pi * Hz * static_cast<double>(F) / 44100.0));
            Out[F * 2] = S;
            Out[F * 2 + 1] = S * RightScale;
        }
        return Out;
    }

    float MaxAbs(const std::vector<float>& Samples) {
        float Max = 0.0f;
        for (const float S : Samples) {
            Max = std::max(Max, std::fabs(S));
        }
        return Max;
    }
} // namespace

TEST(PeakLimiter, UnderTheCeilingItIsExactlyThePlainGain) {
    PeakLimiter L;
    L.Prepare(44100);
    std::vector<float> In = Sine(4096, 0.4f, 0.5f);
    std::vector<float> Out = In;
    L.Process(Out.data(), 4096, 2, 2.0f); // 0.8 peak: under -0.1 dBFS
    for (std::size_t I = 0; I < In.size(); ++I) {
        ASSERT_EQ(Out[I], In[I] * 2.0f) << "bit-identical to the gain multiply at " << I;
    }
    EXPECT_EQ(L.GetEnvelope(), 1.0f);
}

TEST(PeakLimiter, ABoostedLoudSignalNeverPassesTheCeilingAndKeepsTheStereoBalance) {
    PeakLimiter L;
    L.Prepare(44100);
    std::vector<float> Out = Sine(44100, 0.9f, 0.5f);
    const std::vector<float> In = Out;
    L.Process(Out.data(), 44100, 2, 1.9953f); // +6 dB: 1.8 peaks before limiting
    EXPECT_LE(MaxAbs(Out), PeakLimiter::DefaultCeiling + 1e-6f);
    EXPECT_GT(MaxAbs(Out), PeakLimiter::DefaultCeiling - 0.01f) << "peaks sit at the ceiling, not far under it";
    for (std::size_t F = 0; F < 44100; ++F) {
        if (std::fabs(In[F * 2]) > 0.1f) {
            ASSERT_NEAR(Out[F * 2 + 1] / Out[F * 2], 0.5f, 1e-4f) << "one gain for both channels at frame " << F;
        }
    }
}

TEST(PeakLimiter, ItIsNotAHardClipTheWaveformKeepsItsShape) {
    // A hard clip flattens the top of a sine: many samples at exactly the ceiling. The limiter
    // scales the whole waveform, so within one held gain the sine stays a sine.
    PeakLimiter L;
    L.Prepare(44100, 1000.0f); // slow release: the gain holds steady across the window checked below
    std::vector<float> Out = Sine(44100, 1.0f, 1.0f, 100.0);
    L.Process(Out.data(), 44100, 2, 2.0f);
    std::size_t AtCeiling = 0;
    for (std::size_t F = 22050; F < 44100; ++F) {
        if (std::fabs(Out[F * 2]) >= PeakLimiter::DefaultCeiling - 1e-4f) {
            ++AtCeiling;
        }
    }
    // Half a second holds 100 peaks; each touches the ceiling for a sample or two. Clipped, two
    // thirds of all samples (about 14,700) would sit on it.
    EXPECT_LT(AtCeiling, 1000u) << "a clipped 100 Hz sine at +6 dB holds the ceiling for thousands of samples";
}

TEST(PeakLimiter, GainRecoversAfterAPeakAndResetStartsAtUnity) {
    PeakLimiter L;
    L.Prepare(44100, 100.0f);
    std::vector<float> Burst = Sine(441, 1.0f);
    L.Process(Burst.data(), 441, 2, 2.0f);
    EXPECT_LT(L.GetEnvelope(), 0.6f) << "a 2.0 peak needs about -6 dB";
    std::vector<float> Quiet(44100 * 2, 0.01f);
    L.Process(Quiet.data(), 44100, 2, 1.0f); // one second: ten release time constants
    EXPECT_NEAR(L.GetEnvelope(), 1.0f, 1e-3f);
    L.Process(Burst.data(), 1, 2, 4.0f);
    L.Reset();
    EXPECT_EQ(L.GetEnvelope(), 1.0f);
}

TEST(PeakLimiter, NaNAndInfSamplesComeOutAsSilenceAndNeverPoisonTheGain) {
    // ADR-0235 (R-06, R-07): std::max ignores a NaN, so it passed through untouched; an Inf drove
    // the gain to 0 and Inf x 0 made NaN. Either can reach the device as full-scale noise.
    PeakLimiter L;
    L.Prepare(44100);
    constexpr float NaN = std::numeric_limits<float>::quiet_NaN();
    constexpr float Inf = std::numeric_limits<float>::infinity();
    std::vector<float> Block = {0.5f, NaN, Inf, 0.5f, -Inf, -0.25f, 0.3f, 0.3f};
    L.Process(Block.data(), 4, 2, 1.5f);
    for (const float S : Block) {
        ASSERT_TRUE(std::isfinite(S));
        EXPECT_LE(std::fabs(S), PeakLimiter::DefaultCeiling + 1e-6f);
    }
    EXPECT_EQ(Block[1], 0.0f);
    EXPECT_EQ(Block[2], 0.0f);
    EXPECT_EQ(Block[4], 0.0f);
    EXPECT_FLOAT_EQ(Block[0], 0.75f) << "the finite neighbour of a NaN is processed normally";
    EXPECT_FLOAT_EQ(L.GetEnvelope(), 1.0f) << "a bad sample must not leave the gain reduced";
    // Audio after the bad frames is unaffected.
    std::vector<float> After = Sine(256, 0.4f);
    const std::vector<float> Expected = After;
    L.Process(After.data(), 256, 2, 1.0f);
    EXPECT_EQ(After, Expected);
}

TEST(PeakLimiter, ANonFiniteGainMutesInsteadOfMakingNaN) {
    PeakLimiter L;
    L.Prepare(44100);
    for (const float Gain : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()}) {
        std::vector<float> Block = Sine(128, 0.5f);
        L.Process(Block.data(), 128, 2, Gain);
        for (const float S : Block) {
            ASSERT_EQ(S, 0.0f) << "gain " << Gain;
        }
        EXPECT_TRUE(std::isfinite(L.GetEnvelope()));
    }
}

TEST(PeakLimiter, SilenceZeroGainAndMonoAreHandled) {
    PeakLimiter L;
    L.Prepare(0); // an unknown rate falls back to 44.1 kHz
    std::vector<float> Zeros(256, 0.0f);
    L.Process(Zeros.data(), 256, 1, 2.0f);
    EXPECT_EQ(MaxAbs(Zeros), 0.0f);
    std::vector<float> Mono(256, 1.5f);
    L.Process(Mono.data(), 256, 1, 1.0f);
    EXPECT_LE(MaxAbs(Mono), PeakLimiter::DefaultCeiling + 1e-6f);
    std::vector<float> Muted(256, 0.9f);
    L.Process(Muted.data(), 128, 2, 0.0f);
    EXPECT_EQ(MaxAbs(Muted), 0.0f);
}
