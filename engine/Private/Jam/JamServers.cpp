#include "engine/Public/Jam/JamServers.h"

#include <algorithm>
#include <array>

#include "engine/Public/Core/Json.h"
#include "engine/Public/Jam/JamLink.h"

namespace unsignedhx {

namespace {
    // One single-node server per region (JAM_OPERATIONS.md, "Production: AWS"). The addresses are
    // Elastic IPs; their certificates are Let's Encrypt IP certificates (ADR-0185). The keys are
    // each server's own identity keys (ADR-0190), current then next, made on the node and fetched
    // through SSM on 2026-11-28 (fingerprints in JAM_OPERATIONS.md, "Server identity keys").
    constexpr std::array<JamBuiltinServer, 2> BuiltinList{{
        {"eu-1", "Europe (Ireland)", "https://52.19.60.1", {"9P0fePnVzYZjHViekHxLpZblsXl2qcULCUxjvKOxgWA", "_dEzWMrnGmbofHSVA_3BKa1QutyX3Umy6GfmNBIsWzw"}},
        {"us-1", "US East (Virginia)", "https://34.224.92.182", {"k5SV8BerRGDRJ9KxQtAoDZGTHzd_qSWJFoCkAOVyTCs", "Lcd7pUqWDB8XCee68yPwGEnYjiZeEbkocEkrsXbHMsk"}},
    }};

    JamServerTarget TargetFor(const JamBuiltinServer& One) { return {.Url = std::string(One.Url), .Label = std::string(One.Label), .Trust = JamServers::TrustFor(One)}; }

    std::vector<JamServerTarget> AllBuiltins(const JamBuiltinServer* First) {
        std::vector<JamServerTarget> Out;
        if (First) {
            Out.push_back(TargetFor(*First));
        }
        for (const JamBuiltinServer& One : BuiltinList) {
            if (&One != First) {
                Out.push_back(TargetFor(One));
            }
        }
        return Out;
    }
} // namespace

std::vector<std::string> JamServerPlan::Urls() const {
    std::vector<std::string> Out;
    Out.reserve(Servers.size());
    for (const JamServerTarget& One : Servers) {
        Out.push_back(One.Url);
    }
    return Out;
}

namespace JamServers {

std::span<const JamBuiltinServer> Builtins() { return BuiltinList; }

const JamBuiltinServer* FindBuiltin(const std::string_view Id) {
    const auto It = std::ranges::find(BuiltinList, Id, &JamBuiltinServer::Id);
    return It == BuiltinList.end() ? nullptr : &*It;
}

JamServerTrust TrustFor(const JamBuiltinServer& Server) {
    JamServerTrust Trust;
    Trust.ServerId = std::string(Server.Id);
    for (const std::string_view Key : Server.Keys) {
        if (!Key.empty()) {
            Trust.PinnedKeys.emplace_back(Key);
        }
    }
    // Our own servers always see their certificates (Caddy's storage, mounted read-only), so a
    // proof that isn't bound to the TLS connection is refused: it would let a relay through.
    Trust.bRequireChannelBinding = true;
    return Trust;
}

std::string EffectiveChoice(const std::string_view StoredChoice, const std::string_view CustomUrl) {
    if (StoredChoice == Auto || StoredChoice == Custom || FindBuiltin(StoredChoice)) {
        return std::string(StoredChoice);
    }
    return std::string(CustomUrl.empty() ? Auto : Custom);
}

JamServerPlan PlanCreate(const std::string_view Choice, const std::string_view CustomUrl, const std::vector<std::string>& CustomKeys) {
    if (Choice == Custom) {
        if (CustomUrl.empty()) {
            return {};
        }
        return {.Servers = {{.Url = std::string(CustomUrl), .Label = std::string(CustomUrl), .Trust = {.ServerId = {}, .PinnedKeys = CustomKeys, .bRequireChannelBinding = false}}}};
    }
    if (const JamBuiltinServer* One = FindBuiltin(Choice)) {
        return {.Servers = {TargetFor(*One)}};
    }
    return {.Servers = AllBuiltins(nullptr), .bByLatency = true};
}

JamServerPlan PlanJoin(const std::string_view Choice, const std::string_view CustomUrl, const std::vector<std::string>& CustomKeys) {
    if (Choice == Custom) {
        return PlanCreate(Choice, CustomUrl, CustomKeys);
    }
    if (const JamBuiltinServer* One = FindBuiltin(Choice)) {
        // The friend's room may be on the other region: the chosen server first, then the rest.
        return {.Servers = AllBuiltins(One)};
    }
    return {.Servers = AllBuiltins(nullptr), .bByLatency = true};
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
    // Unsigned on purpose (ADR-0190): the probe carries nothing about the user, and its answer only
    // orders the built-in servers, each of which must still prove its key before anything is sent.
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
