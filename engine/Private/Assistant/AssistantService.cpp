#include "engine/Public/Assistant/AssistantService.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <span>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

namespace {
    bool IsValidModel(const std::string& Model) {
        return !Model.empty() && Model.size() <= 128 && std::ranges::all_of(Model, [](const char C) {
                   return (C >= 'A' && C <= 'Z') || (C >= 'a' && C <= 'z') || (C >= '0' && C <= '9') || std::string_view("._:/-").find(C) != std::string_view::npos;
               });
    }
} // namespace

AssistantService::AssistantService(std::filesystem::path InDirectory, SecretProtectorOptions InKeyProtection)
    : Directory(std::move(InDirectory)), Keys(Directory, std::move(InKeyProtection)), Ledger(Directory / "spend.json"), Http("Unrecorded-assistant"),
      Providers(DefaultAssistantProviders()) {
    Transport = [this](const HttpRequest& Request, const std::stop_token& Token) { return Http.Send(Request, Token); };
    std::scoped_lock Lock(Mutex);
    LoadConfig();
}

AssistantService::~AssistantService() {
    CurrentStop.request_stop();
}

void AssistantService::LoadConfig() {
    std::ifstream In(Directory / "config.json", std::ios::binary);
    if (!In) {
        return;
    }
    const std::string Text((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
    Result<nlohmann::json> Parsed = ParseJson(Text, JsonLimits{.MaxDepth = 8, .MaxBytes = 64 * 1024});
    if (!Parsed || !Parsed->is_object()) {
        YTM_LOG(LogAssistant, Warning, "assistant/config.json is unreadable; using defaults");
        return;
    }
    const nlohmann::json& Doc = *Parsed;
    bEnabled = Doc.value("enabled", false);
    bLocalOnly = Doc.value("local_only", false);
    Selected = Doc.value("selected", std::string{});
    if (const auto Caps = Doc.find("caps"); Caps != Doc.end() && Caps->is_object()) {
        Ledger.SetCaps(Caps->value("session_usd", 1.0), Caps->value("monthly_usd", 10.0));
    }
    if (const auto List = Doc.find("providers"); List != Doc.end() && List->is_object()) {
        for (AssistantProvider& P : Providers) {
            const auto It = List->find(P.Id);
            if (It == List->end() || !It->is_object()) {
                continue;
            }
            const std::string Url = It->value("base_url", P.DefaultBaseUrl);
            // A stored URL that no longer passes the transport rule falls back to the preset.
            if (CheckAssistantEndpoint(Url, false)) {
                P.BaseUrl = Url;
            }
            if (const std::string Model = It->value("model", P.Model); Model.empty() || IsValidModel(Model)) {
                P.Model = Model;
            }
            Consents[P.Id] = It->value("consent_version", 0);
        }
    }
}

void AssistantService::SaveConfig() const {
    nlohmann::json List = nlohmann::json::object();
    for (const AssistantProvider& P : Providers) {
        const auto It = Consents.find(P.Id);
        List[P.Id] = {{"base_url", P.BaseUrl}, {"model", P.Model}, {"consent_version", It == Consents.end() ? 0 : It->second}};
    }
    const auto [SessionCap, MonthlyCap] = Ledger.GetCaps();
    const std::string Text = nlohmann::json({{"enabled", bEnabled}, {"local_only", bLocalOnly}, {"selected", Selected}, {"providers", List},
                                             {"caps", {{"session_usd", SessionCap}, {"monthly_usd", MonthlyCap}}}})
                                 .dump(2);
    std::error_code Ec;
    std::filesystem::create_directories(Directory, Ec);
    if (Result<void> Saved = WriteFileAtomic(Directory / "config.json", std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
        !Saved) {
        YTM_LOG(LogAssistant, Warning, "Couldn't save assistant settings: {}", Saved.error().ToString());
    }
}

AssistantProvider* AssistantService::FindProvider(const std::string& Id) {
    const auto It = std::ranges::find(Providers, Id, &AssistantProvider::Id);
    return It == Providers.end() ? nullptr : &*It;
}

AssistantState AssistantService::GetState() const {
    std::scoped_lock Lock(Mutex);
    AssistantState S;
    S.bEnabled = bEnabled;
    S.bLocalOnly = bLocalOnly;
    S.SelectedProvider = Selected;
    for (const AssistantProvider& P : Providers) {
        const auto It = Consents.find(P.Id);
        S.Providers.push_back(AssistantProviderView{P, Keys.HasKey(P.Id), It != Consents.end() && It->second == DisclosureVersion, P.BaseUrl != P.DefaultBaseUrl,
                                                    IsLoopbackEndpoint(P.BaseUrl)});
    }
    S.SessionUsd = Ledger.GetSessionUsd();
    S.MonthUsd = Ledger.GetMonthUsd();
    std::tie(S.SessionCapUsd, S.MonthlyCapUsd) = Ledger.GetCaps();
    S.bBusy = bBusy.load();
    return S;
}

void AssistantService::SetEnabled(const bool bInEnabled) {
    std::scoped_lock Lock(Mutex);
    bEnabled = bInEnabled;
    if (!bEnabled) {
        CurrentStop.request_stop();
        Session.reset();
    }
    SaveConfig();
}

void AssistantService::SetLocalOnly(const bool bInLocalOnly) {
    std::scoped_lock Lock(Mutex);
    bLocalOnly = bInLocalOnly;
    Session.reset();
    SaveConfig();
}

Result<void> AssistantService::SelectProvider(const std::string& ProviderId) {
    std::scoped_lock Lock(Mutex);
    if (!FindProvider(ProviderId)) {
        return MakeError(ErrorCode::InvalidArgument, "unknown provider");
    }
    Selected = ProviderId;
    Session.reset();
    SaveConfig();
    return {};
}

Result<void> AssistantService::SetProviderEndpoint(const std::string& ProviderId, const std::string& BaseUrl, const std::string& Model) {
    std::scoped_lock Lock(Mutex);
    AssistantProvider* P = FindProvider(ProviderId);
    if (!P) {
        return MakeError(ErrorCode::InvalidArgument, "unknown provider");
    }
    const std::string Url = BaseUrl.empty() ? P->DefaultBaseUrl : BaseUrl;
    if (Result<void> Ok = CheckAssistantEndpoint(Url, false); !Ok) {
        return Ok;
    }
    if (!Model.empty() && !IsValidModel(Model)) {
        return MakeError(ErrorCode::InvalidArgument, "the model name has characters a model id can't have");
    }
    if (Url != P->BaseUrl) {
        // A new destination is a new recipient of the user's data: consent must be given again.
        Consents[P->Id] = 0;
    }
    P->BaseUrl = Url;
    P->Model = Model;
    Session.reset();
    SaveConfig();
    return {};
}

Result<void> AssistantService::SaveKey(const std::string& ProviderId, const std::string& Key) {
    {
        std::scoped_lock Lock(Mutex);
        if (!FindProvider(ProviderId)) {
            return MakeError(ErrorCode::InvalidArgument, "unknown provider");
        }
    }
    return Keys.Save(ProviderId, Key);
}

Result<void> AssistantService::RemoveKey(const std::string& ProviderId) {
    return Keys.Remove(ProviderId);
}

std::string AssistantService::GetDisclosure(const std::string& ProviderId) const {
    std::scoped_lock Lock(Mutex);
    const auto It = std::ranges::find(Providers, ProviderId, &AssistantProvider::Id);
    if (It == Providers.end()) {
        return {};
    }
    const bool bLocal = IsLoopbackEndpoint(It->BaseUrl);
    std::string Text = std::format("When you use the assistant with {}, Unrecorded sends to {}:\n", It->DisplayName, It->BaseUrl);
    Text += "- what you type in the assistant panel and the conversation so far\n"
            "- results of the tools the model asks for: listening summaries (top artists and tracks, minutes, streaks), recent plays, "
            "what is playing, the queue, library counts, and YouTube Music search results\n"
            "- for Liner Notes stories: that year's local listening stats\n"
            "Never sent: your Google session, cookies or API keys of other providers, playlist names (unless you allow them for AI), "
            "lyrics, incognito plays.\n";
    if (bLocal) {
        Text += "This endpoint is on this computer, so nothing leaves it.\n";
    } else {
        Text += std::format("The provider keeps API data under its own policy ({}). Retention and zero-data-retention are not defaults; check your account settings there.\n",
                            It->RetentionPolicyUrl.empty() ? "see the provider's site" : It->RetentionPolicyUrl);
    }
    if (It->BaseUrl != It->DefaultBaseUrl) {
        Text += "Warning: this is a custom address, not the provider's own. Everything above, and your API key, goes to whoever runs it.\n";
    }
    return Text;
}

Result<void> AssistantService::SetConsent(const std::string& ProviderId, const bool bConsented) {
    std::scoped_lock Lock(Mutex);
    if (!FindProvider(ProviderId)) {
        return MakeError(ErrorCode::InvalidArgument, "unknown provider");
    }
    Consents[ProviderId] = bConsented ? DisclosureVersion : 0;
    if (!bConsented && Selected == ProviderId) {
        CurrentStop.request_stop();
        Session.reset();
    }
    SaveConfig();
    return {};
}

void AssistantService::SetSpendCaps(const double SessionCapUsd, const double MonthlyCapUsd) {
    std::scoped_lock Lock(Mutex);
    Ledger.SetCaps(SessionCapUsd, MonthlyCapUsd);
    SaveConfig();
}

void AssistantService::SetTools(const IAssistantTools* InTools) {
    std::scoped_lock Lock(Mutex);
    Tools = InTools;
    Session.reset();
}

void AssistantService::SetTransportForTests(AssistantSession::SendFn InSend) {
    std::scoped_lock Lock(Mutex);
    Transport = std::move(InSend);
    Session.reset();
}

Result<void> AssistantService::PrepareSession() {
    if (!bEnabled) {
        return MakeError(ErrorCode::InvalidState, "the assistant is off (Settings > Assistant)");
    }
    AssistantProvider* P = FindProvider(Selected);
    if (!P) {
        return MakeError(ErrorCode::InvalidState, "pick a provider first");
    }
    if (const auto It = Consents.find(P->Id); It == Consents.end() || It->second != DisclosureVersion) {
        return MakeError(ErrorCode::Forbidden, "review and accept what is sent to " + P->DisplayName + " first");
    }
    if (Result<void> Ok = CheckAssistantEndpoint(P->BaseUrl, bLocalOnly); !Ok) {
        return Ok;
    }
    if (P->bNeedsKey && !Keys.HasKey(P->Id)) {
        return MakeError(ErrorCode::NotSignedIn, "add an API key for " + P->DisplayName + " first");
    }
    if (P->Model.empty()) {
        return MakeError(ErrorCode::InvalidState, "pick a model for " + P->DisplayName + " first");
    }
    if (!Session || Session->GetProvider().Id != P->Id) {
        const std::string Id = P->Id;
        Session = std::make_shared<AssistantSession>(*P, bLocalOnly, Transport, [this, Id] { return Keys.Load(Id); }, Tools, Ledger);
    }
    return {};
}

void AssistantService::Send(const std::string& UserText, AssistantSession::EventFn OnEvent, std::function<void(Result<AssistantTurnOutcome>)> Done) {
    std::stop_token Token;
    {
        std::scoped_lock Lock(Mutex);
        if (Result<void> Ready = PrepareSession(); !Ready) {
            if (Done) {
                Done(std::unexpected(Ready.error()));
            }
            return;
        }
        if (bBusy.exchange(true)) {
            if (Done) {
                Done(MakeError(ErrorCode::InvalidState, "the assistant is still answering"));
            }
            return;
        }
        CurrentStop = std::stop_source();
        Token = CurrentStop.get_token();
    }
    Pool.Submit([this, UserText, OnEvent = std::move(OnEvent), Done = std::move(Done), Token](std::stop_token PoolToken) {
        std::stop_source Both;
        std::stop_callback A(Token, [&Both] { Both.request_stop(); });
        std::stop_callback B(PoolToken, [&Both] { Both.request_stop(); });
        Result<AssistantTurnOutcome> Outcome = MakeError(ErrorCode::InvalidState, "the assistant was reset");
        std::shared_ptr<AssistantSession> S;
        {
            std::scoped_lock Lock(Mutex);
            S = Session;
        }
        if (S) {
            Outcome = S->RunTurn(UserText, Both.get_token(), OnEvent);
        }
        bBusy.store(false);
        if (Done) {
            Done(std::move(Outcome));
        }
    });
}

void AssistantService::Narrate(const std::string& Instruction, const nlohmann::json& Data, std::function<void(Result<std::string>)> Done) {
    {
        std::scoped_lock Lock(Mutex);
        if (Result<void> Ready = PrepareSession(); !Ready) {
            if (Done) {
                Done(std::unexpected(Ready.error()));
            }
            return;
        }
    }
    Pool.Submit([this, Instruction, Data, Done = std::move(Done)](std::stop_token PoolToken) {
        std::shared_ptr<AssistantSession> S;
        {
            std::scoped_lock Lock(Mutex);
            S = Session;
        }
        Result<std::string> Outcome = S ? S->RunOneShot(Instruction, Data, PoolToken) : MakeError(ErrorCode::InvalidState, "the assistant was reset");
        if (Done) {
            Done(std::move(Outcome));
        }
    });
}

void AssistantService::Cancel() {
    std::scoped_lock Lock(Mutex);
    CurrentStop.request_stop();
}

void AssistantService::ResetConversation() {
    std::scoped_lock Lock(Mutex);
    CurrentStop.request_stop();
    if (Session && !bBusy.load()) {
        Session->Reset();
    }
}

} // namespace unsignedhx
