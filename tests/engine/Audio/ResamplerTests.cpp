#include <gtest/gtest.h>

#include <cmath>
#include <numbers>
#include <vector>

#include "engine/Public/Audio/VariableRateResampler.h"

using namespace unsignedhx;

namespace {
    /** Infinite mono sine source at Hz (44.1k), tracking frames pulled. */
    struct SineSource {
        double Hz;
        std::size_t Next = 0;
        std::size_t operator()(float* Dst, std::size_t Max) {
            for (std::size_t I = 0; I < Max; ++I, ++Next) {
                Dst[I] = static_cast<float>(std::sin(2 * std::numbers::pi * Hz * static_cast<double>(Next) / 44100.0));
            }
            return Max;
        }
    };

    double Frequency(const std::vector<float>& X) {
        std::size_t Crossings = 0;
        for (std::size_t I = 1; I < X.size(); ++I) {
            if ((X[I - 1] < 0 && X[I] >= 0) || (X[I - 1] >= 0 && X[I] < 0)) { ++Crossings; }
        }
        return (Crossings / 2.0) / (static_cast<double>(X.size()) / 44100.0);
    }
} // namespace

TEST(VariableRateResampler, RateShiftsPitchAndMediaClockProportionally) {
    for (const double Rate : {1.0, 1.02, 0.98}) {
        VariableRateResampler R(1, 512);
        SineSource Src{440.0};
        std::vector<float> Out;
        std::vector<float> Block(512);
        std::size_t Consumed = 0;
        for (int Call = 0; Call < 400; ++Call) { // ~4.6 s of output
            const std::size_t Got = R.Process(Src, Block.data(), Block.size(), Rate);
            ASSERT_EQ(Got, Block.size());
            Out.insert(Out.end(), Block.begin(), Block.end());
            Consumed += R.GetConsumedFrames();
        }
        EXPECT_NEAR(Frequency(Out), 440.0 * Rate, 1.0) << "rate " << Rate;
        // Media time advances at Rate x wall time (this is what the position clock counts).
        EXPECT_NEAR(static_cast<double>(Consumed) / static_cast<double>(Out.size()), Rate, 0.002) << "rate " << Rate;
    }
}

TEST(VariableRateResampler, OutputIsContinuousAcrossCallsAndRateChanges) {
    VariableRateResampler R(1, 256);
    SineSource Src{220.0};
    std::vector<float> Out;
    std::vector<float> Block(256);
    double Rate = 1.0;
    for (int Call = 0; Call < 300; ++Call) {
        Rate = (Call / 50) % 2 ? 1.02 : 0.98; // switch rate every 50 callbacks
        R.Process(Src, Block.data(), Block.size(), Rate);
        Out.insert(Out.end(), Block.begin(), Block.end());
    }
    // A 220 Hz unit sine changes by at most ~0.032 per sample; clicks would show as big jumps.
    float MaxStep = 0;
    for (std::size_t I = 1000; I < Out.size(); ++I) { MaxStep = std::max(MaxStep, std::abs(Out[I] - Out[I - 1])); }
    EXPECT_LT(MaxStep, 0.04f);
}

TEST(VariableRateResampler, UnityRateIsTransparentAfterWarmup) {
    VariableRateResampler R(2, 128);
    std::size_t Next = 0;
    auto Ramp = [&](float* Dst, std::size_t Max) {
        for (std::size_t I = 0; I < Max; ++I, ++Next) { Dst[I * 2] = static_cast<float>(Next); Dst[I * 2 + 1] = -static_cast<float>(Next); }
        return Max;
    };
    std::vector<float> Block(128 * 2);
    std::vector<float> Out;
    for (int Call = 0; Call < 10; ++Call) {
        R.Process(Ramp, Block.data(), 128, 1.0);
        Out.insert(Out.end(), Block.begin(), Block.end());
    }
    // At rate 1 the cubic passes through samples exactly: output is the source delayed by the warmup.
    for (std::size_t F = 10; F < Out.size() / 2; ++F) {
        EXPECT_FLOAT_EQ(Out[F * 2] - Out[(F - 1) * 2], 1.0f);
        EXPECT_FLOAT_EQ(Out[F * 2 + 1], -Out[F * 2]) << "channels stay independent";
    }
}

TEST(VariableRateResampler, DrySourceProducesPartialOutput) {
    VariableRateResampler R(1, 64);
    std::size_t Remaining = 40;
    auto Finite = [&](float* Dst, std::size_t Max) {
        const std::size_t N = std::min(Max, Remaining);
        std::fill(Dst, Dst + N, 0.5f);
        Remaining -= N;
        return N;
    };
    std::vector<float> Block(64);
    const std::size_t Got = R.Process(Finite, Block.data(), 64, 1.0);
    EXPECT_LT(Got, 64u);
    EXPECT_GT(Got, 30u);
}
