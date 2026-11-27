#include "tools/drift-meter/Analysis/SignalPrep.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace unsignedhx {
    namespace {
        /** Kernel half-width in output periods: 8 gives a ~-74 dB stopband once windowed, plenty for correlation. */
        constexpr double HalfWidthOutputPeriods = 8.0;
        /** Cutoff as a fraction of the lower rate: 0.45 leaves a transition band below Nyquist. */
        constexpr double CutoffFraction = 0.45;
        /** Kernel lookup table resolution (entries per input sample of offset). */
        constexpr int TableStepsPerSample = 512;
    } // namespace

    MonoSignal SignalPrep::DownmixToMono(const PcmAudio& Audio) {
        MonoSignal Out;
        Out.SampleRate = static_cast<double>(Audio.SampleRate);
        if (Audio.Channels == 0) {
            return Out;
        }
        const std::size_t Frames = Audio.GetFrameCount();
        Out.Samples.resize(Frames);
        const float Scale = 1.0F / static_cast<float>(Audio.Channels);
        for (std::size_t F = 0; F < Frames; ++F) {
            float Sum = 0.0F;
            for (std::size_t C = 0; C < Audio.Channels; ++C) {
                Sum += Audio.Interleaved[F * Audio.Channels + C];
            }
            Out.Samples[F] = Sum * Scale;
        }
        return Out;
    }

    MonoSignal SignalPrep::Resample(const MonoSignal& Input, const double TargetRate) {
        if (TargetRate <= 0.0 || Input.SampleRate <= 0.0 || Input.Samples.empty() || std::abs(Input.SampleRate - TargetRate) < 1e-9) {
            MonoSignal Copy = Input;
            if (TargetRate > 0.0 && Input.SampleRate <= 0.0) {
                Copy.Samples.clear();
                Copy.SampleRate = TargetRate;
            }
            return Copy;
        }

        const double Ratio = Input.SampleRate / TargetRate;            // input samples per output sample
        const double Cutoff = CutoffFraction * std::min(Input.SampleRate, TargetRate) / Input.SampleRate; // cycles per input sample
        const double HalfWidth = HalfWidthOutputPeriods * std::max(Ratio, 1.0); // in input samples

        // Tabulate h(x) = 2 fc sinc(2 fc x) * Blackman(x / HalfWidth) on a fine grid so the inner
        // loop is a table lookup with linear interpolation instead of sin() calls.
        const int TableSize = static_cast<int>(std::ceil(HalfWidth * TableStepsPerSample)) + 2;
        std::vector<double> Table(static_cast<std::size_t>(TableSize));
        for (int I = 0; I < TableSize; ++I) {
            const double X = static_cast<double>(I) / TableStepsPerSample;
            if (X > HalfWidth) {
                Table[static_cast<std::size_t>(I)] = 0.0;
                continue;
            }
            const double Arg = 2.0 * Cutoff * X;
            const double Sinc = X == 0.0 ? 1.0 : std::sin(std::numbers::pi * Arg) / (std::numbers::pi * Arg);
            const double W = (X / HalfWidth + 1.0) * 0.5; // map [-H, H] to [0, 1]; symmetric so X >= 0 is enough
            const double Blackman = 0.42 - 0.5 * std::cos(2.0 * std::numbers::pi * W) + 0.08 * std::cos(4.0 * std::numbers::pi * W);
            Table[static_cast<std::size_t>(I)] = 2.0 * Cutoff * Sinc * Blackman;
        }
        const auto Kernel = [&Table, TableSize](const double X) {
            const double Pos = std::abs(X) * TableStepsPerSample;
            const int Index = static_cast<int>(Pos);
            if (Index + 1 >= TableSize) {
                return 0.0;
            }
            const double Frac = Pos - Index;
            return Table[static_cast<std::size_t>(Index)] * (1.0 - Frac) + Table[static_cast<std::size_t>(Index) + 1] * Frac;
        };

        MonoSignal Out;
        Out.SampleRate = TargetRate;
        const auto InputCount = static_cast<std::ptrdiff_t>(Input.Samples.size());
        const auto OutputCount = static_cast<std::size_t>(std::floor(static_cast<double>(Input.Samples.size()) / Ratio));
        Out.Samples.resize(OutputCount);
        for (std::size_t N = 0; N < OutputCount; ++N) {
            const double Center = static_cast<double>(N) * Ratio;
            const auto First = std::max<std::ptrdiff_t>(0, static_cast<std::ptrdiff_t>(std::ceil(Center - HalfWidth)));
            const auto Last = std::min<std::ptrdiff_t>(InputCount - 1, static_cast<std::ptrdiff_t>(std::floor(Center + HalfWidth)));
            double Sum = 0.0;
            for (std::ptrdiff_t K = First; K <= Last; ++K) {
                Sum += static_cast<double>(Input.Samples[static_cast<std::size_t>(K)]) * Kernel(static_cast<double>(K) - Center);
            }
            Out.Samples[N] = static_cast<float>(Sum);
        }
        return Out;
    }

    MonoSignal SignalPrep::Prepare(const PcmAudio& Audio, const double TargetRate) {
        return Resample(DownmixToMono(Audio), TargetRate);
    }
} // namespace unsignedhx
