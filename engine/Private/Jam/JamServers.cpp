#include "engine/Public/Jam/JamServers.h"

#include <algorithm>
#include <array>

#include "engine/Public/Core/Json.h"
#include "engine/Public/Jam/JamLink.h"

namespace unsignedhx {

namespace {
    // One single-node server per region (JAM_OPERATIONS.md, "Production: AWS"). The addresses are
    // Elastic IPs; their certificates are Let's Encrypt IP certificates (ADR-0185).
    constexpr std::array<JamBuiltinServer, 2> BuiltinList{{
        {"eu-1", "Europe (Ireland)", "https://52.19.60.1"},
        {"us-1", "US East (Virginia)", "https://34.224.92.182"},
    }};

    std::vector<std::string> AllBuiltinUrls(std::string_view First) {
        std::vector<std::string> Out;
        if (!First.empty()) {
            Out.emplace_back(First);
        }
        for (const JamBuiltinServer& One : BuiltinList) {
            if (One.Url != First) {
                Out.emplace_back(One.Url);
            }
        }
        return Out;
    }
} // namespace

namespace JamServers {

std::span<const JamBuiltinServer> Builtins() { return BuiltinList; }

const JamBuiltinServer* FindBuiltin(const std::string_view Id) {
    const auto It = std::ranges::find(BuiltinList, Id, &JamBuiltinServer::Id);
    return It == BuiltinList.end() ? nullptr : &*It;
}

std::string EffectiveChoice(const std::string_view StoredChoice, const std::string_view CustomUrl) {
    if (StoredChoice == Auto || StoredChoice == Custom || FindBuiltin(StoredChoice)) {
        return std::string(StoredChoice);
    }
    return std::string(CustomUrl.empty() ? Auto : Custom);
}

JamServerPlan PlanCreate(const std::string_view Choice, const std::string_view CustomUrl) {
    if (Choice == Custom) {
        return CustomUrl.empty() ? JamServerPlan{} : JamServerPlan{.Urls = {std::string(CustomUrl)}};
    }
    if (const JamBuiltinServer* One = FindBuiltin(Choice)) {
        return {.Urls = {std::string(One->Url)}};
    }
    return {.Urls = AllBuiltinUrls({}), .bByLatency = true};
}

JamServerPlan PlanJoin(const std::string_view Choice, const std::string_view CustomUrl) {
    if (Choice == Custom) {
        return PlanCreate(Choice, CustomUrl);
    }
    if (const JamBuiltinServer* One = FindBuiltin(Choice)) {
        // The friend's room may be on the other region: the chosen server first, then the rest.
        return {.Urls = AllBuiltinUrls(One->Url)};
    }
    return {.Urls = AllBuiltinUrls({}), .bByLatency = true};
}

std::vector<std::string> OrderByLatency(const std::vector<JamServerProbe>& Probes) {
    std::vector<const JamServerProbe*> Answered;
    std::vector<std::string> Out;
    for (const JamServerProbe& One : Probes) {
        if (One.RttMs) {
            Answered.push_back(&One);
        }
    }
    std::ranges::stable_sort(Answered, {}, [](const JamServerProbe* P) { return *P->RttMs; });
    for (const JamServerProbe* One : Answered) {
        Out.push_back(One->Url);
    }
    for (const JamServerProbe& One : Probes) {
        if (!One.RttMs) {
            Out.push_back(One.Url);
        }
    }
    return Out;
}

std::optional<double> MeasureRtt(IJamTransport& Net, const std::string& ServerUrl, const std::chrono::milliseconds Timeout) {
    const Result<JamServerAddress> Address = JamLink::ParseServerUrl(ServerUrl);
    if (!Address) {
        return std::nullopt;
    }
    const std::string Url = Address->HttpUrl("/meta");
    std::optional<double> Best;
    for (int Attempt = 0; Attempt < 2; ++Attempt) {
        const auto Start = std::chrono::steady_clock::now();
        const Result<JamHttpResponse> Response = Net.Request("GET", Url, {}, Timeout);
        const double Ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - Start).count();
        if (!Response || Response->Status != 200) {
            return Best;
        }
        const Result<nlohmann::json> Meta = ParseJson(Response->Body, JsonLimits{.MaxDepth = 8, .MaxBytes = IJamTransport::MaxBodyBytes});
        if (!Meta || !Meta->is_object()) {
            return std::nullopt;
        }
        if (const auto Service = Meta->find("service"); Service == Meta->end() || !Service->is_string() || Service->get<std::string>() != "unrecorded-jam") {
            return std::nullopt;
        }
        Best = Best ? std::min(*Best, Ms) : Ms;
    }
    return Best;
}

} // namespace JamServers
} // namespace unsignedhx
