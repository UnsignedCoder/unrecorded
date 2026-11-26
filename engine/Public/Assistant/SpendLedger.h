#pragma once
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>

#include "engine/Public/Assistant/AssistantTypes.h"
#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /** @brief Price of a model in US dollars per million tokens. */
    struct ModelPrice {
        /** Input $/MTok. */
        double InputPerMTok = 0.0;
        /** Output $/MTok. */
        double OutputPerMTok = 0.0;
        /** True if the price came from the table, false if it is the conservative fallback. */
        bool bKnown = false;
    };

    /**
     * @brief The assistant's spend meter with hard stops (plan 13.7, AI_AND_MCP §3 "Cost and loop controls").
     *
     * Costs are estimated from the provider's reported token usage and the pricing table below
     * (Anthropic first-party rates from the claude-api reference, cached 2026-10-06; check
     * https://www.anthropic.com/pricing before relying on them). Keyless models on a loopback endpoint
     * cost nothing. Any other model not in the table is charged at a deliberately high fallback
     * ($10 / $50 per MTok), so an unknown price can only stop early, never late.
     *
     * Two caps, both hard: per app session and per calendar month (UTC). The month total is
     * stored in `<DataDir>/assistant/spend.json` so restarts don't reset it. CanSpend() is
     * checked **before** every request; a request that would start at or over a cap is refused.
     *
     * @note Thread-safe.
     */
    class SpendLedger {
    public:
        /**
         * @param InFile spend.json (created on first record).
         * @param InSessionCapUsd Per-session cap.
         * @param InMonthlyCapUsd Per-month cap.
         */
        SpendLedger(std::filesystem::path InFile, double InSessionCapUsd = 1.0, double InMonthlyCapUsd = 10.0);

        /** @brief The price used for a provider's model (0 for loopback endpoints). */
        static ModelPrice PriceFor(const AssistantProvider& Provider);
        /** @brief Dollars for a usage at a price. */
        static double CostUsd(const ModelPrice& Price, std::int64_t InputTokens, std::int64_t OutputTokens);

        /** @brief True if both caps have room. OutWhy gets a user-facing reason when not. */
        bool CanSpend(std::string& OutWhy);
        /** @brief Adds a request's cost (and saves the month total). */
        void Record(const AssistantProvider& Provider, std::int64_t InputTokens, std::int64_t OutputTokens);

        /** @brief Spent this app session (USD). */
        double GetSessionUsd() const;
        /** @brief Spent this month (USD). */
        double GetMonthUsd();
        /** @brief Changes the caps (Settings). Values are clamped to 0..1000. */
        void SetCaps(double SessionCapUsd, double MonthlyCapUsd);
        /** @brief Current caps (session, month). */
        std::pair<double, double> GetCaps() const;

        /** @brief Test hook: the month key used ("2026-11"); empty = the real clock. */
        void SetMonthOverride(std::string Month) { MonthOverride = std::move(Month); }

    private:
        /** Loads the stored month total if it belongs to the current month. Caller holds Mutex. */
        void LoadMonth();
        /** "YYYY-MM" (UTC). */
        std::string CurrentMonth() const;

        /** spend.json. */
        std::filesystem::path File;
        /** Guards everything below. */
        mutable std::mutex Mutex;
        /** Caps. */
        double SessionCapUsd = 1.0;
        double MonthlyCapUsd = 10.0;
        /** Totals. */
        double SessionUsd = 0.0;
        double MonthUsd = 0.0;
        /** Month MonthUsd belongs to. */
        std::string LoadedMonth;
        /** Test month. */
        std::string MonthOverride;
    };
} // namespace unsignedhx
