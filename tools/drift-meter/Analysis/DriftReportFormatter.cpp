#include "tools/drift-meter/Analysis/DriftReportFormatter.h"

#include <cmath>
#include <format>

namespace unsignedhx {
    namespace {
        /** Sign convention, repeated in both outputs so a report is self-explanatory. */
        constexpr const char* SignNote = "lag > 0: A plays later than B (A is behind); lag < 0: A is ahead";

        /** @brief JSON number with fixed precision; non-finite values become 0 (JSON has no NaN). */
        std::string Number(const double Value, const int Decimals = 3) {
            if (!std::isfinite(Value)) {
                return "0";
            }
            return std::format("{:.{}f}", Value, Decimals);
        }
    } // namespace

    std::string DriftReportFormatter::FormatTable(const DriftReport& Report, const DriftReportContext& Context) {
        std::string Out;
        Out += std::format("drift-meter ({})\n  A: {}\n  B: {}\n", Context.Mode, Context.SourceA, Context.SourceB);
        for (const auto& [Name, Value] : Context.Facts) {
            Out += Value == std::floor(Value) ? std::format("  {}: {:.0f}\n", Name, Value) : std::format("  {}: {:.2f}\n", Name, Value);
        }
        Out += std::format("  analysed {:.1f} s, window {:.0f} ms, hop {:.0f} ms, max lag {:.0f} ms, {:.0f} Hz working rate\n\n",
                           Report.DurationSec, Report.Options.WindowMs, Report.Options.HopMs, Report.Options.MaxLagMs,
                           Report.Options.WorkingRate);

        Out += "    t (s)    lag (ms)    peak   ratio   A dBFS   B dBFS  status\n";
        for (const WindowResult& Window : Report.Windows) {
            if (Window.Verdict == WindowVerdict::Silent) {
                Out += std::format("  {:7.2f}  {:>10}  {:>6}  {:>6}  {:7.1f}  {:7.1f}  {}\n", Window.TimeSec, "-", "-", "-", Window.RmsDbfsA,
                                   Window.RmsDbfsB, WindowVerdictToString(Window.Verdict));
                continue;
            }
            Out += std::format("  {:7.2f}  {:+10.2f}  {:6.3f}  {:6.1f}  {:7.1f}  {:7.1f}  {}\n", Window.TimeSec, Window.LagMs,
                               Window.PeakCorrelation, Window.PeakRatio, Window.RmsDbfsA, Window.RmsDbfsB,
                               WindowVerdictToString(Window.Verdict));
        }

        const DriftSummary& S = Report.Summary;
        Out += std::format("\n{} of {} windows accepted ({})\n", S.AcceptedCount, S.WindowCount, SignNote);
        if (S.AcceptedCount == 0) {
            Out += "no confident windows: is the same audio playing in both, and audible?\n";
            return Out;
        }
        Out += std::format("  mean lag    {:+9.2f} ms   (constant offset)\n", S.MeanLagMs);
        Out += std::format("  std dev     {:9.2f} ms   (jitter; p95 |lag - mean| {:.2f} ms)\n", S.StdDevLagMs, S.JitterP95Ms);
        Out += std::format("  range       {:+9.2f} .. {:+.2f} ms\n", S.MinLagMs, S.MaxLagMs);
        Out += std::format("  |lag| p50   {:9.2f} ms\n", S.AbsP50Ms);
        Out += std::format("  |lag| p95   {:9.2f} ms   (Jam target: under 300, aim under 50)\n", S.AbsP95Ms);
        Out += std::format("  |lag| max   {:9.2f} ms\n", S.AbsMaxMs);
        return Out;
    }

    std::string DriftReportFormatter::FormatJson(const DriftReport& Report, const DriftReportContext& Context) {
        const DriftOptions& O = Report.Options;
        const DriftSummary& S = Report.Summary;
        std::string Out = "{\n";
        Out += "  \"tool\": \"drift-meter\",\n  \"version\": 1,\n";
        Out += std::format("  \"mode\": \"{}\",\n  \"a\": \"{}\",\n  \"b\": \"{}\",\n", EscapeJson(Context.Mode), EscapeJson(Context.SourceA),
                           EscapeJson(Context.SourceB));
        Out += std::format("  \"sign\": \"{}\",\n", SignNote);
        Out += std::format("  \"duration_s\": {},\n", Number(Report.DurationSec));
        Out += std::format("  \"options\": {{\"working_rate_hz\": {}, \"window_ms\": {}, \"hop_ms\": {}, \"max_lag_ms\": {}, "
                           "\"min_peak\": {}, \"min_ratio\": {}, \"min_rms_dbfs\": {}, \"pre_emphasis\": {}}},\n",
                           Number(O.WorkingRate, 0), Number(O.WindowMs, 1), Number(O.HopMs, 1), Number(O.MaxLagMs, 1),
                           Number(O.MinPeakCorrelation), Number(O.MinPeakRatio), Number(O.MinRmsDbfs, 1), O.bPreEmphasis ? "true" : "false");

        Out += "  \"facts\": {";
        for (std::size_t I = 0; I < Context.Facts.size(); ++I) {
            Out += std::format("{}\"{}\": {}", I == 0 ? "" : ", ", EscapeJson(Context.Facts[I].first), Number(Context.Facts[I].second));
        }
        Out += "},\n";

        Out += std::format("  \"summary\": {{\"windows\": {}, \"accepted\": {}, \"mean_lag_ms\": {}, \"stddev_lag_ms\": {}, "
                           "\"min_lag_ms\": {}, \"max_lag_ms\": {}, \"abs_p50_ms\": {}, \"abs_p95_ms\": {}, \"abs_max_ms\": {}, "
                           "\"jitter_p95_ms\": {}}},\n",
                           S.WindowCount, S.AcceptedCount, Number(S.MeanLagMs), Number(S.StdDevLagMs), Number(S.MinLagMs),
                           Number(S.MaxLagMs), Number(S.AbsP50Ms), Number(S.AbsP95Ms), Number(S.AbsMaxMs), Number(S.JitterP95Ms));

        Out += "  \"windows\": [";
        for (std::size_t I = 0; I < Report.Windows.size(); ++I) {
            const WindowResult& W = Report.Windows[I];
            Out += std::format("{}\n    {{\"t_s\": {}, \"lag_ms\": {}, \"peak\": {}, \"ratio\": {}, \"rms_a_dbfs\": {}, \"rms_b_dbfs\": {}, "
                               "\"status\": \"{}\"}}",
                               I == 0 ? "" : ",", Number(W.TimeSec), Number(W.LagMs), Number(W.PeakCorrelation, 4), Number(W.PeakRatio, 2),
                               Number(W.RmsDbfsA, 1), Number(W.RmsDbfsB, 1), WindowVerdictToString(W.Verdict));
        }
        Out += Report.Windows.empty() ? "]\n}\n" : "\n  ]\n}\n";
        return Out;
    }

    std::string DriftReportFormatter::EscapeJson(const std::string& Text) {
        std::string Out;
        Out.reserve(Text.size());
        for (const char Raw : Text) {
            const auto Char = static_cast<unsigned char>(Raw);
            switch (Char) {
                case '"':
                    Out += "\\\"";
                    break;
                case '\\':
                    Out += "\\\\";
                    break;
                case '\n':
                    Out += "\\n";
                    break;
                case '\r':
                    Out += "\\r";
                    break;
                case '\t':
                    Out += "\\t";
                    break;
                default:
                    if (Char < 0x20) {
                        Out += std::format("\\u{:04x}", static_cast<unsigned>(Char));
                    } else {
                        Out += Raw;
                    }
                    break;
            }
        }
        return Out;
    }
} // namespace unsignedhx
