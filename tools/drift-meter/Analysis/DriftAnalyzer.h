#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "engine/Public/Core/Result.h"
#include "tools/drift-meter/Analysis/SignalPrep.h"

namespace unsignedhx {
    /** @brief Tuning knobs for one drift analysis run. */
    struct DriftOptions {
        /** Rate both signals are resampled to before correlating (Hz). 8 kHz gives 0.125 ms per sample before sub-sample refinement. */
        double WorkingRate = 8000.0;
        /** Length of each analysis window (ms). */
        double WindowMs = 2000.0;
        /** Step between window starts (ms). */
        double HopMs = 1000.0;
        /** Largest |lag| searched (ms). A peak on this boundary is rejected (the true lag is probably further out). */
        double MaxLagMs = 1000.0;
        /** Windows whose peak normalized correlation is below this are rejected as unrelated audio. */
        double MinPeakCorrelation = 0.5;
        /** Windows whose peak / second-peak ratio is below this are rejected as ambiguous (repetitive music). */
        double MinPeakRatio = 1.2;
        /** Windows whose RMS in A or B is below this level (dBFS) are rejected as silent. */
        double MinRmsDbfs = -60.0;
        /** The second peak is searched at least this far (ms) from the main peak, so pitch-period ripples next to it don't count as ambiguity. */
        double SecondPeakExclusionMs = 25.0;
        /**
         * Apply a first-order pre-emphasis (x[n] - 0.95 x[n-1]) to both signals. It flattens music's
         * bass-heavy spectrum and sharpens the peak, but weights the upper partials that decorrelate
         * first when the lag moves inside a window (clock drift, rate correction), so it is off by default.
         */
        bool bPreEmphasis = false;
    };

    /** @brief Why a window was or wasn't used. */
    enum class WindowVerdict : std::uint8_t {
        /** Confident measurement, counted in the summary. */
        Accepted,
        /** A or B is below MinRmsDbfs in this window. */
        Silent,
        /** The best correlation is below MinPeakCorrelation. */
        LowPeak,
        /** The second-best peak is too close to the best (peak ratio below MinPeakRatio). */
        Ambiguous,
        /** The peak sits on the ±MaxLagMs boundary. */
        AtLagLimit,
    };

    /** @brief Stable lower-case name of a verdict ("ok", "silent", "low-peak", "ambiguous", "at-lag-limit"). */
    std::string_view WindowVerdictToString(WindowVerdict Verdict);

    /** @brief Measurement for one analysis window. */
    struct WindowResult {
        /** Centre of the window on the shared time base, seconds from the start. */
        double TimeSec = 0.0;
        /**
         * Lag of A relative to B in milliseconds, sub-sample refined.
         * Positive: A plays LATER than B (A is behind), i.e. A(t) ~ B(t - LagMs).
         * Negative: A plays earlier than B (A is ahead).
         */
        double LagMs = 0.0;
        /** Peak normalized (Pearson) correlation in [-1, 1]; 1 means identical up to gain. */
        double PeakCorrelation = 0.0;
        /** Peak divided by the best correlation outside the main lobe; large means unambiguous. */
        double PeakRatio = 0.0;
        /** RMS level of A over the searched segment (dBFS). */
        double RmsDbfsA = 0.0;
        /** RMS level of B over the window (dBFS). */
        double RmsDbfsB = 0.0;
        /** Whether the window counts. */
        WindowVerdict Verdict = WindowVerdict::Accepted;
    };

    /** @brief Statistics over the accepted windows. */
    struct DriftSummary {
        /** Windows analysed. */
        std::size_t WindowCount = 0;
        /** Windows accepted (the statistics below are over these). */
        std::size_t AcceptedCount = 0;
        /** Mean signed lag (ms): the constant offset between A and B. */
        double MeanLagMs = 0.0;
        /** Standard deviation of the signed lag (ms): the jitter around that offset. */
        double StdDevLagMs = 0.0;
        /** Smallest signed lag (ms). */
        double MinLagMs = 0.0;
        /** Largest signed lag (ms). */
        double MaxLagMs = 0.0;
        /** Median of |lag| (ms). */
        double AbsP50Ms = 0.0;
        /** 95th percentile of |lag| (ms): the number the Jam target (p95 under 300 ms, aim 50 ms) is about. */
        double AbsP95Ms = 0.0;
        /** Largest |lag| (ms). */
        double AbsMaxMs = 0.0;
        /** 95th percentile of |lag - mean| (ms): jitter with the constant offset removed. */
        double JitterP95Ms = 0.0;
    };

    /** @brief Per-window results plus their summary. */
    struct DriftReport {
        /** One entry per analysed window, in time order. */
        std::vector<WindowResult> Windows;
        /** Statistics over the accepted windows. */
        DriftSummary Summary;
        /** Options the run used. */
        DriftOptions Options;
        /** Seconds of overlapping audio analysed. */
        double DurationSec = 0.0;
    };

    /**
     * @brief Measures the time offset between two recordings of the same audio, window by window.
     *
     * Both signals are resampled to DriftOptions::WorkingRate (they may arrive at different
     * rates) and optionally pre-emphasised. For each window of B (WindowMs long, every HopMs),
     * the analyzer computes the normalized cross-correlation against A at every lag in
     * ±MaxLagMs using one zero-padded radix-2 FFT product, divides by the sliding energy of A
     * (prefix sums) to get a true Pearson coefficient per lag, picks the best lag and refines
     * it to a fraction of a sample with a parabola through the peak and its two neighbours.
     *
     * Confidence has two parts: the peak correlation itself (low means the windows don't
     * contain the same audio) and the ratio of the peak to the best correlation more than
     * SecondPeakExclusionMs away (low means a repeating pattern makes the answer ambiguous).
     *
     * A window is only analysed when B's whole window and A's whole search segment lie inside
     * the recordings, so the first and last MaxLagMs of a run never produce windows.
     *
     * @note Stateless; safe to call from any thread.
     * @see JAM_CLIENT_SYNC.md, roadmap 10.8.2.
     */
    class DriftAnalyzer {
    public:
        /**
         * @brief Runs the windowed analysis.
         * @param A First recording (its lag is reported relative to B).
         * @param B Reference recording.
         * @param Options Tuning knobs.
         * @return The report, or InvalidArgument for bad options / too little overlapping audio.
         */
        static Result<DriftReport> Analyze(const MonoSignal& A, const MonoSignal& B, const DriftOptions& Options);

        /**
         * @brief Summary statistics over the accepted windows of a result list.
         * @param Windows Per-window results.
         * @return The summary (zeros when nothing was accepted).
         */
        static DriftSummary Summarize(std::span<const WindowResult> Windows);

        /**
         * @brief Percentile with linear interpolation between closest ranks (NumPy's default).
         * @param Values Samples (need not be sorted).
         * @param Percent Percentile in [0, 100]; clamped.
         * @return The percentile, or 0 for an empty input.
         */
        static double Percentile(std::span<const double> Values, double Percent);
    };
} // namespace unsignedhx
