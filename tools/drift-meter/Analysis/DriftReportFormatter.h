#pragma once
#include <string>
#include <utility>
#include <vector>

#include "tools/drift-meter/Analysis/DriftAnalyzer.h"

namespace unsignedhx {
    /** @brief Where the two signals came from, for the report header. */
    struct DriftReportContext {
        /** "capture" or "wav". */
        std::string Mode;
        /** Human description of input A (a PID or a file path). */
        std::string SourceA;
        /** Human description of input B. */
        std::string SourceB;
        /** Extra numeric facts about the inputs (capture discontinuities, timeline corrections, ...). */
        std::vector<std::pair<std::string, double>> Facts;
    };

    /**
     * @brief Renders a DriftReport as a console table or as a JSON document.
     *
     * The JSON layout (version 1) is stable so scripts can track drift across builds:
     * `{ "tool", "version", "mode", "a", "b", "sign", "options": {...}, "facts": {...},
     *    "summary": {...}, "windows": [ { "t_s", "lag_ms", "peak", "ratio", "rms_a_dbfs",
     *    "rms_b_dbfs", "status" } ] }`. Lags are milliseconds; positive means A plays later
     * than B.
     *
     * @note Pure string building; no I/O.
     */
    class DriftReportFormatter {
    public:
        /**
         * @brief Multi-line human-readable report (per-window table, then the summary).
         * @param Report Analysis result.
         * @param Context Input description.
         * @return Text ending in a newline.
         */
        static std::string FormatTable(const DriftReport& Report, const DriftReportContext& Context);

        /**
         * @brief JSON report.
         * @param Report Analysis result.
         * @param Context Input description.
         * @return A complete JSON document ending in a newline.
         */
        static std::string FormatJson(const DriftReport& Report, const DriftReportContext& Context);

        /**
         * @brief Escapes a string for inclusion inside JSON double quotes.
         * @param Text Raw text (UTF-8 passes through; control characters become \\u escapes).
         * @return Escaped text without the surrounding quotes.
         */
        static std::string EscapeJson(const std::string& Text);
    };
} // namespace unsignedhx
