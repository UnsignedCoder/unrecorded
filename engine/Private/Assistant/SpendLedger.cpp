#include "engine/Public/Assistant/SpendLedger.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <fstream>
#include <span>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/Json.h"

namespace unsignedhx {

namespace {
    /** Anthropic first-party prices, $/MTok (claude-api reference, cached 2026-10-06). */
    struct PriceRow {
        const char* Model;
        double Input;
        double Output;
    };
    constexpr PriceRow AnthropicPrices[] = {
        {"claude-fable-5-1", 10.0, 50.0}, {"claude-fable-5", 10.0, 50.0}, {"claude-opus-5-5", 4.0, 20.0}, {"claude-opus-5", 5.0, 25.0},
        {"claude-opus-4-8", 5.0, 25.0},   {"claude-opus-4-7", 5.0, 25.0}, {"claude-opus-4-6", 5.0, 25.0}, {"claude-sonnet-5-5", 2.0, 10.0},
        {"claude-sonnet-5", 2.0, 10.0},   {"claude-sonnet-4-6", 3.0, 15.0}, {"claude-haiku-5-5", 0.10, 0.50}, {"claude-haiku-4-5", 1.0, 5.0},
    };
    /** Unknown remote models: deliberately expensive, so a missing price stops early. */
    constexpr ModelPrice FallbackPrice{10.0, 50.0, false};
} // namespace

SpendLedger::SpendLedger(std::filesystem::path InFile, const double InSessionCapUsd, const double InMonthlyCapUsd)
    : File(std::move(InFile)), SessionCapUsd(std::clamp(InSessionCapUsd, 0.0, 1000.0)), MonthlyCapUsd(std::clamp(InMonthlyCapUsd, 0.0, 1000.0)) {}

ModelPrice SpendLedger::PriceFor(const AssistantProvider& Provider) {
    // A keyless server on this computer is free; a loopback URL with a provider key (a local
    // proxy to a paid API) is still charged.
    if (IsLoopbackEndpoint(Provider.BaseUrl) && !Provider.bNeedsKey) {
        return ModelPrice{0.0, 0.0, true};
    }
    if (Provider.Api == AssistantApi::Anthropic) {
        for (const PriceRow& Row : AnthropicPrices) {
            if (Provider.Model == Row.Model) {
                return ModelPrice{Row.Input, Row.Output, true};
            }
        }
    }
    return FallbackPrice;
}

double SpendLedger::CostUsd(const ModelPrice& Price, const std::int64_t InputTokens, const std::int64_t OutputTokens) {
    return (static_cast<double>(std::max<std::int64_t>(0, InputTokens)) * Price.InputPerMTok +
            static_cast<double>(std::max<std::int64_t>(0, OutputTokens)) * Price.OutputPerMTok) / 1'000'000.0;
}

std::string SpendLedger::CurrentMonth() const {
    if (!MonthOverride.empty()) {
        return MonthOverride;
    }
    const auto Today = std::chrono::year_month_day{std::chrono::floor<std::chrono::days>(std::chrono::system_clock::now())};
    return std::format("{:04}-{:02}", static_cast<int>(Today.year()), static_cast<unsigned>(Today.month()));
}

void SpendLedger::LoadMonth() {
    const std::string Month = CurrentMonth();
    if (LoadedMonth == Month) {
        return;
    }
    LoadedMonth = Month;
    MonthUsd = 0.0;
    std::ifstream In(File, std::ios::binary);
    if (!In) {
        return;
    }
    const std::string Text((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
    Result<nlohmann::json> Parsed = ParseJson(Text, JsonLimits{.MaxDepth = 4, .MaxBytes = 4096});
    if (Parsed && Parsed->is_object() && Parsed->value("month", std::string{}) == Month) {
        const auto It = Parsed->find("usd");
        if (It != Parsed->end() && It->is_number()) {
            MonthUsd = std::clamp(It->get<double>(), 0.0, 1e6);
        }
    }
}

bool SpendLedger::CanSpend(std::string& OutWhy) {
    std::scoped_lock Lock(Mutex);
    LoadMonth();
    if (SessionUsd >= SessionCapUsd) {
        OutWhy = std::format("The assistant reached this session's spending limit (${:.2f}). Raise it in Settings or restart the app.", SessionCapUsd);
        return false;
    }
    if (MonthUsd >= MonthlyCapUsd) {
        OutWhy = std::format("The assistant reached this month's spending limit (${:.2f}). Raise it in Settings.", MonthlyCapUsd);
        return false;
    }
    return true;
}

void SpendLedger::Record(const AssistantProvider& Provider, const std::int64_t InputTokens, const std::int64_t OutputTokens) {
    const double Cost = CostUsd(PriceFor(Provider), InputTokens, OutputTokens);
    std::scoped_lock Lock(Mutex);
    LoadMonth();
    SessionUsd += Cost;
    MonthUsd += Cost;
    const std::string Text = nlohmann::json({{"month", LoadedMonth}, {"usd", MonthUsd}}).dump();
    std::error_code Ec;
    std::filesystem::create_directories(File.parent_path(), Ec);
    (void)WriteFileAtomic(File, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
}

double SpendLedger::GetSessionUsd() const {
    std::scoped_lock Lock(Mutex);
    return SessionUsd;
}

double SpendLedger::GetMonthUsd() {
    std::scoped_lock Lock(Mutex);
    LoadMonth();
    return MonthUsd;
}

void SpendLedger::SetCaps(const double InSessionCapUsd, const double InMonthlyCapUsd) {
    std::scoped_lock Lock(Mutex);
    SessionCapUsd = std::clamp(InSessionCapUsd, 0.0, 1000.0);
    MonthlyCapUsd = std::clamp(InMonthlyCapUsd, 0.0, 1000.0);
}

std::pair<double, double> SpendLedger::GetCaps() const {
    std::scoped_lock Lock(Mutex);
    return {SessionCapUsd, MonthlyCapUsd};
}

} // namespace unsignedhx
