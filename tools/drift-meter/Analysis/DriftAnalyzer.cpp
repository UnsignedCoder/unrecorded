#include "tools/drift-meter/Analysis/DriftAnalyzer.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <format>

#include "tools/drift-meter/Analysis/Fft.h"

namespace unsignedhx {
    namespace {
        /** Pre-emphasis coefficient: 1 - 0.95 z^-1, about +32 dB at Nyquist relative to DC (1.95 / 0.05). */
        constexpr double PreEmphasisCoefficient = 0.95;
        /** Second peaks below this are clamped here so the ratio stays finite. */
        constexpr double SecondPeakFloor = 1e-3;
        /** Ratios are capped for display; anything above is "unambiguous" anyway. */
        constexpr double MaxPeakRatio = 1000.0;

        /** @brief Cumulative sums of x and x^2 so any range's mean and energy cost O(1). */
        struct PrefixSums {
            /** Sum[i] = x[0] + ... + x[i - 1]. */
            std::vector<double> Sum;
            /** SumSq[i] = x[0]^2 + ... + x[i - 1]^2. */
            std::vector<double> SumSq;

            /** @brief Builds the sums for one signal. */
            explicit PrefixSums(const std::vector<float>& Samples) : Sum(Samples.size() + 1, 0.0), SumSq(Samples.size() + 1, 0.0) {
                for (std::size_t I = 0; I < Samples.size(); ++I) {
                    const double X = Samples[I];
                    Sum[I + 1] = Sum[I] + X;
                    SumSq[I + 1] = SumSq[I] + X * X;
                }
            }

            /** @brief Sum of x over [Begin, Begin + Count). */
            double RangeSum(const std::size_t Begin, const std::size_t Count) const { return Sum[Begin + Count] - Sum[Begin]; }

            /** @brief Sum of x^2 over [Begin, Begin + Count). */
            double RangeSumSq(const std::size_t Begin, const std::size_t Count) const { return SumSq[Begin + Count] - SumSq[Begin]; }

            /** @brief RMS over the range in dBFS (very low floor for digital silence). */
            double RangeDbfs(const std::size_t Begin, const std::size_t Count) const {
                const double MeanSquare = Count == 0 ? 0.0 : std::max(0.0, RangeSumSq(Begin, Count)) / static_cast<double>(Count);
                return 10.0 * std::log10(MeanSquare + 1e-20);
            }
        };

        /** @brief y[n] = x[n] - k x[n - 1]. */
        std::vector<float> PreEmphasize(const std::vector<float>& Samples) {
            std::vector<float> Out(Samples.size());
            float Previous = 0.0F;
            for (std::size_t I = 0; I < Samples.size(); ++I) {
                Out[I] = static_cast<float>(Samples[I] - PreEmphasisCoefficient * Previous);
                Previous = Samples[I];
            }
            return Out;
        }
    } // namespace

    std::string_view WindowVerdictToString(const WindowVerdict Verdict) {
        switch (Verdict) {
            case WindowVerdict::Accepted:
                return "ok";
            case WindowVerdict::Silent:
                return "silent";
            case WindowVerdict::LowPeak:
                return "low-peak";
            case WindowVerdict::Ambiguous:
                return "ambiguous";
            case WindowVerdict::AtLagLimit:
                return "at-lag-limit";
        }
        return "unknown";
    }

    Result<DriftReport> DriftAnalyzer::Analyze(const MonoSignal& A, const MonoSignal& B, const DriftOptions& Options) {
        if (!(Options.WorkingRate >= 1000.0 && Options.WorkingRate <= 48000.0)) {
            return MakeError(ErrorCode::InvalidArgument, "working rate must be between 1000 and 48000 Hz");
        }
        if (!(Options.WindowMs >= 100.0 && Options.WindowMs <= 30000.0)) {
            return MakeError(ErrorCode::InvalidArgument, "window must be between 100 and 30000 ms");
        }
        if (!(Options.HopMs >= 10.0)) {
            return MakeError(ErrorCode::InvalidArgument, "hop must be at least 10 ms");
        }
        if (!(Options.MaxLagMs >= 1.0 && Options.MaxLagMs <= 10000.0)) {
            return MakeError(ErrorCode::InvalidArgument, "max lag must be between 1 and 10000 ms");
        }
        if (A.SampleRate <= 0.0 || B.SampleRate <= 0.0) {
            return MakeError(ErrorCode::InvalidArgument, "input has no sample rate");
        }

        const double Rate = Options.WorkingRate;
        const MonoSignal RawA = SignalPrep::Resample(A, Rate);
        const MonoSignal RawB = SignalPrep::Resample(B, Rate);
        const std::vector<float> CorrA = Options.bPreEmphasis ? PreEmphasize(RawA.Samples) : RawA.Samples;
        const std::vector<float> CorrB = Options.bPreEmphasis ? PreEmphasize(RawB.Samples) : RawB.Samples;

        const auto Window = static_cast<std::size_t>(std::llround(Options.WindowMs * Rate / 1000.0));
        const auto MaxLag = static_cast<std::size_t>(std::llround(Options.MaxLagMs * Rate / 1000.0));
        const auto Hop = std::max<std::size_t>(1, static_cast<std::size_t>(std::llround(Options.HopMs * Rate / 1000.0)));
        const std::size_t LengthA = CorrA.size();
        const std::size_t LengthB = CorrB.size();
        const std::size_t SegmentLength = Window + 2 * MaxLag;

        if (LengthA < SegmentLength || LengthB < Window + MaxLag) {
            return MakeError(ErrorCode::InvalidArgument,
                             std::format("need at least {:.1f} s of audio in both inputs (window + 2 x max lag)", static_cast<double>(SegmentLength) / Rate));
        }
        // B's window is [Start, Start + Window); A's search segment is [Start - MaxLag, Start + Window + MaxLag).
        const std::size_t LastStart = std::min(LengthB - Window, LengthA - Window - MaxLag);

        const PrefixSums RawSumsA(RawA.Samples);
        const PrefixSums RawSumsB(RawB.Samples);
        const PrefixSums CorrSumsA(CorrA);

        const std::size_t FftSize = Fft::NextPowerOfTwo(SegmentLength);
        const Fft Transform(FftSize);
        std::vector<std::complex<double>> SpectrumA(FftSize);
        std::vector<std::complex<double>> SpectrumB(FftSize);
        std::vector<double> Correlation(2 * MaxLag + 1);
        const auto ExclusionSamples = static_cast<std::size_t>(std::llround(Options.SecondPeakExclusionMs * Rate / 1000.0));

        DriftReport Report;
        Report.Options = Options;
        Report.DurationSec = static_cast<double>(std::min(LengthA, LengthB)) / Rate;

        for (std::size_t Start = MaxLag; Start <= LastStart; Start += Hop) {
            const std::size_t SegmentStart = Start - MaxLag;
            WindowResult Measured;
            Measured.TimeSec = (static_cast<double>(Start) + static_cast<double>(Window) / 2.0) / Rate;
            Measured.RmsDbfsA = RawSumsA.RangeDbfs(SegmentStart, SegmentLength);
            Measured.RmsDbfsB = RawSumsB.RangeDbfs(Start, Window);
            if (Measured.RmsDbfsA < Options.MinRmsDbfs || Measured.RmsDbfsB < Options.MinRmsDbfs) {
                Measured.Verdict = WindowVerdict::Silent;
                Report.Windows.push_back(Measured);
                continue;
            }

            // Mean-removed B makes sum(B'[i] A[i + j]) the covariance, whatever A's local mean is.
            double MeanB = 0.0;
            for (std::size_t I = 0; I < Window; ++I) {
                MeanB += CorrB[Start + I];
            }
            MeanB /= static_cast<double>(Window);
            double EnergyB = 0.0;
            std::fill(SpectrumA.begin(), SpectrumA.end(), std::complex<double>{});
            std::fill(SpectrumB.begin(), SpectrumB.end(), std::complex<double>{});
            for (std::size_t I = 0; I < Window; ++I) {
                const double Centered = CorrB[Start + I] - MeanB;
                SpectrumB[I] = Centered;
                EnergyB += Centered * Centered;
            }
            for (std::size_t I = 0; I < SegmentLength; ++I) {
                SpectrumA[I] = CorrA[SegmentStart + I];
            }

            // Circular correlation; FftSize >= Window + 2 MaxLag so lags 0..2 MaxLag never wrap.
            Transform.Forward(SpectrumA);
            Transform.Forward(SpectrumB);
            for (std::size_t K = 0; K < FftSize; ++K) {
                SpectrumA[K] *= std::conj(SpectrumB[K]);
            }
            Transform.Inverse(SpectrumA);

            std::size_t PeakIndex = 0;
            for (std::size_t J = 0; J <= 2 * MaxLag; ++J) {
                const double SumA = CorrSumsA.RangeSum(SegmentStart + J, Window);
                const double VarianceA = CorrSumsA.RangeSumSq(SegmentStart + J, Window) - SumA * SumA / static_cast<double>(Window);
                const double Denominator = std::sqrt(std::max(0.0, VarianceA) * EnergyB);
                Correlation[J] = Denominator > 1e-12 ? SpectrumA[J].real() / Denominator : 0.0;
                if (Correlation[J] > Correlation[PeakIndex]) {
                    PeakIndex = J;
                }
            }
            const double Peak = Correlation[PeakIndex];

            // Main lobe: walk downhill on both sides; the second peak is searched outside it
            // and outside the exclusion radius, so the ratio measures gross ambiguity only.
            std::size_t LobeLeft = PeakIndex;
            while (LobeLeft > 0 && Correlation[LobeLeft - 1] < Correlation[LobeLeft]) {
                --LobeLeft;
            }
            std::size_t LobeRight = PeakIndex;
            while (LobeRight < 2 * MaxLag && Correlation[LobeRight + 1] < Correlation[LobeRight]) {
                ++LobeRight;
            }
            const std::size_t ExcludeLeft = std::min(LobeLeft, PeakIndex >= ExclusionSamples ? PeakIndex - ExclusionSamples : 0);
            const std::size_t ExcludeRight = std::max(LobeRight, std::min(2 * MaxLag, PeakIndex + ExclusionSamples));
            double SecondPeak = -1.0;
            for (std::size_t J = 0; J <= 2 * MaxLag; ++J) {
                if (J >= ExcludeLeft && J <= ExcludeRight) {
                    continue;
                }
                SecondPeak = std::max(SecondPeak, Correlation[J]);
            }

            double Offset = 0.0;
            double RefinedPeak = Peak;
            if (PeakIndex > 0 && PeakIndex < 2 * MaxLag) {
                const double Left = Correlation[PeakIndex - 1];
                const double Right = Correlation[PeakIndex + 1];
                const double Curvature = Left - 2.0 * Peak + Right;
                if (Curvature < 0.0) {
                    Offset = std::clamp(0.5 * (Left - Right) / Curvature, -0.5, 0.5);
                    RefinedPeak = Peak - 0.25 * (Left - Right) * Offset;
                }
            }

            Measured.LagMs = (static_cast<double>(PeakIndex) - static_cast<double>(MaxLag) + Offset) * 1000.0 / Rate;
            Measured.PeakCorrelation = std::min(1.0, RefinedPeak);
            Measured.PeakRatio = std::min(MaxPeakRatio, Peak / std::max(SecondPeak, SecondPeakFloor));
            if (PeakIndex == 0 || PeakIndex == 2 * MaxLag) {
                Measured.Verdict = WindowVerdict::AtLagLimit;
            } else if (Measured.PeakCorrelation < Options.MinPeakCorrelation) {
                Measured.Verdict = WindowVerdict::LowPeak;
            } else if (Measured.PeakRatio < Options.MinPeakRatio) {
                Measured.Verdict = WindowVerdict::Ambiguous;
            } else {
                Measured.Verdict = WindowVerdict::Accepted;
            }
            Report.Windows.push_back(Measured);
        }

        Report.Summary = Summarize(Report.Windows);
        return Report;
    }

    DriftSummary DriftAnalyzer::Summarize(const std::span<const WindowResult> Windows) {
        DriftSummary Summary;
        Summary.WindowCount = Windows.size();
        std::vector<double> Lags;
        for (const WindowResult& Window : Windows) {
            if (Window.Verdict == WindowVerdict::Accepted) {
                Lags.push_back(Window.LagMs);
            }
        }
        Summary.AcceptedCount = Lags.size();
        if (Lags.empty()) {
            return Summary;
        }

        double Sum = 0.0;
        for (const double Lag : Lags) {
            Sum += Lag;
        }
        Summary.MeanLagMs = Sum / static_cast<double>(Lags.size());
        double SquaredDeviation = 0.0;
        std::vector<double> AbsLags;
        std::vector<double> Deviations;
        for (const double Lag : Lags) {
            SquaredDeviation += (Lag - Summary.MeanLagMs) * (Lag - Summary.MeanLagMs);
            AbsLags.push_back(std::abs(Lag));
            Deviations.push_back(std::abs(Lag - Summary.MeanLagMs));
        }
        // Population standard deviation: the windows are the whole measurement, not a sample of one.
        Summary.StdDevLagMs = std::sqrt(SquaredDeviation / static_cast<double>(Lags.size()));
        Summary.MinLagMs = *std::ranges::min_element(Lags);
        Summary.MaxLagMs = *std::ranges::max_element(Lags);
        Summary.AbsP50Ms = Percentile(AbsLags, 50.0);
        Summary.AbsP95Ms = Percentile(AbsLags, 95.0);
        Summary.AbsMaxMs = *std::ranges::max_element(AbsLags);
        Summary.JitterP95Ms = Percentile(Deviations, 95.0);
        return Summary;
    }

    double DriftAnalyzer::Percentile(const std::span<const double> Values, const double Percent) {
        if (Values.empty()) {
            return 0.0;
        }
        std::vector<double> Sorted(Values.begin(), Values.end());
        std::ranges::sort(Sorted);
        const double Clamped = std::clamp(Percent, 0.0, 100.0);
        const double Position = Clamped / 100.0 * static_cast<double>(Sorted.size() - 1);
        const auto Lower = static_cast<std::size_t>(std::floor(Position));
        const std::size_t Upper = std::min(Lower + 1, Sorted.size() - 1);
        const double Fraction = Position - static_cast<double>(Lower);
        return Sorted[Lower] + (Sorted[Upper] - Sorted[Lower]) * Fraction;
    }
} // namespace unsignedhx
