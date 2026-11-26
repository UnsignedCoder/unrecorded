#include "engine/Public/Mcp/ConsentGate.h"

#include <format>

#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

const char* ConsentVerdictName(const ConsentVerdict Verdict) {
    switch (Verdict) {
    case ConsentVerdict::AllowedOnce: return "allowed_once";
    case ConsentVerdict::AllowedByGrant: return "allowed_by_grant";
    case ConsentVerdict::Denied: return "denied";
    case ConsentVerdict::TimedOut: return "timed_out";
    case ConsentVerdict::Refused: return "refused";
    case ConsentVerdict::Cancelled: return "cancelled";
    }
    return "denied";
}

ConsentGate::ConsentGate(ConsentGateConfig InConfig, const IJamRoleSource* InJam, NowFunction InNow)
    : Config(InConfig), Jam(InJam), Now(std::move(InNow)) {}

ConsentGate::~ConsentGate() { CancelAllPending(); }

void ConsentGate::SetPresenter(IConsentPresenter* InPresenter) {
    std::scoped_lock Lock(Mutex);
    Presenter = InPresenter;
}

int ConsentGate::GrantBudgetFor(const std::string& ToolName) const {
    // Only these two are ever grantable; queue_replace (and anything new) is not (B1).
    if (ToolName == "queue_add") {
        return Config.QueueAddGrantTracks;
    }
    if (ToolName == "playback_control") {
        return Config.PlaybackGrantActions;
    }
    return 0;
}

int ConsentGate::PruneUses(GrantState& State, const Clock::time_point At) const {
    while (!State.Uses.empty() && At - State.Uses.front().first >= Config.GrantWindow) {
        State.Uses.pop_front();
    }
    int Used = 0;
    for (const auto& [When, Units] : State.Uses) {
        Used += Units;
    }
    State.Grant.UsedUnits = Used;
    return Used;
}

bool ConsentGate::CountDenial(const std::string& ClientId, const Clock::time_point At) {
    auto& List = Denials[ClientId];
    List.push_back(At);
    while (!List.empty() && At - List.front() >= Config.DenialWindow) {
        List.pop_front();
    }
    if (static_cast<int>(List.size()) < Config.DenialsToSuspend) {
        return false;
    }
    Suspended.insert(ClientId);
    List.clear();
    // A suspended client keeps nothing it was granted.
    std::erase_if(Grants, [&](const auto& Pair) { return Pair.first.first == ClientId; });
    return true;
}

ConsentOutcome ConsentGate::RequestWrite(const AiCaller& Caller, const WriteProposal& Proposal, std::stop_token Cancel) {
    const JamRole Role = Jam ? Jam->GetJamRole() : JamRole::None;
    std::unique_lock Lock(Mutex);
    if (!bAiEnabled) {
        return {false, ConsentVerdict::Refused, "AI access is switched off in Unrecorded."};
    }
    if (Disabled.contains(Caller.ClientId)) {
        return {false, ConsentVerdict::Refused, "This AI client is switched off in Unrecorded."};
    }
    if (Suspended.contains(Caller.ClientId)) {
        return {false, ConsentVerdict::Refused, "This AI client is suspended after repeated denials. The user can re-enable it in Unrecorded."};
    }
    if (Role == JamRole::Guest) {
        return {false, ConsentVerdict::Refused, "AI changes are not available to Jam guests."};
    }
    const Clock::time_point At = Now();

    // A grant covers the write only outside a Jam, for a grantable tool, and never for a write that
    // replaces or empties the queue (the gate re-checks; a tool can't opt into a grant).
    const int Budget = GrantBudgetFor(Proposal.ToolName);
    const bool bGrantable = Budget > 0 && !Proposal.bReplacesOrEmptiesQueue && Role == JamRole::None;
    if (bGrantable) {
        if (auto It = Grants.find({Caller.ClientId, Proposal.ToolName}); It != Grants.end()) {
            const int Used = PruneUses(It->second, At);
            if (Used + Proposal.BudgetUnits <= It->second.Grant.BudgetUnits) {
                It->second.Uses.emplace_back(At, Proposal.BudgetUnits);
                It->second.Grant.UsedUnits = Used + Proposal.BudgetUnits;
                return {true, ConsentVerdict::AllowedByGrant, "Allowed by the session grant."};
            }
            // Budget spent: fall through to a prompt.
        }
    }

    for (const auto& [Id, P] : Prompts) {
        if (P.Prompt.Caller.ClientId == Caller.ClientId) {
            return {false, ConsentVerdict::Refused, "Another change from this client is waiting for the user's answer."};
        }
    }
    if (!Presenter) {
        return {false, ConsentVerdict::Refused, "Nobody is available to approve the change."};
    }

    ConsentPrompt Prompt;
    Prompt.PromptId = NextPromptId++;
    Prompt.Caller = Caller;
    Prompt.Proposal = Proposal;
    Prompt.bGrantOffered = bGrantable;
    Prompt.bJamHostWarning = Role == JamRole::Host;
    Prompt.ButtonLock = Config.ButtonLock;
    Prompt.Timeout = Config.PromptTimeout;
    if (bGrantable) {
        Prompt.GrantDescription = Proposal.ToolName == "queue_add"
                                      ? std::format("up to {} songs per {} minutes", Budget, Config.GrantWindow.count())
                                      : std::format("up to {} playback actions per {} minutes", Budget, Config.GrantWindow.count());
    }
    const std::uint64_t Id = Prompt.PromptId;
    Prompts.emplace(Id, Pending{Prompt, At, std::nullopt, false});
    IConsentPresenter* Show = Presenter;
    Lock.unlock();
    Show->ShowPrompt(Prompt);
    Lock.lock();
    // The lock starts when the dialog is shown, not when the request was made.
    if (auto It = Prompts.find(Id); It != Prompts.end()) {
        It->second.ShownAt = Now();
    }

    const Clock::time_point Deadline = Now() + Config.PromptTimeout;
    ConsentOutcome Outcome{false, ConsentVerdict::TimedOut, "The user didn't answer in time, so the change was not made."};
    while (true) {
        auto It = Prompts.find(Id);
        if (It == Prompts.end() || It->second.bCancelled) {
            Outcome = {false, ConsentVerdict::Cancelled, "The request was cancelled."};
            break;
        }
        if (It->second.Answer) {
            switch (*It->second.Answer) {
            case ConsentChoice::Deny:
                Outcome = {false, ConsentVerdict::Denied, "The user denied the change."};
                break;
            case ConsentChoice::AllowOnce:
                Outcome = {true, ConsentVerdict::AllowedOnce, "The user allowed the change."};
                break;
            case ConsentChoice::AllowWithGrant: {
                Outcome = {true, ConsentVerdict::AllowedOnce, "The user allowed the change and granted this tool for the session."};
                GrantState& State = Grants[{Caller.ClientId, Proposal.ToolName}];
                State.Grant = ConsentGrant{Caller.ClientId, Caller.DisplayName, Proposal.ToolName, Budget, 0, Config.GrantWindow};
                State.Uses.clear();
                State.Uses.emplace_back(Now(), Proposal.BudgetUnits);
                State.Grant.UsedUnits = Proposal.BudgetUnits;
                break;
            }
            }
            break;
        }
        if (Cancel.stop_requested()) {
            Outcome = {false, ConsentVerdict::Cancelled, "The request was cancelled."};
            break;
        }
        if (Now() >= Deadline) {
            break; // timed out: deny
        }
        // Bounded waits so an injected test clock and the stop token are both noticed.
        Changed.wait_for(Lock, Cancel, std::chrono::milliseconds(50), [&] {
            const auto Found = Prompts.find(Id);
            return Found == Prompts.end() || Found->second.Answer.has_value() || Found->second.bCancelled;
        });
    }
    Prompts.erase(Id);
    bool bSuspendedNow = false;
    if (Outcome.Verdict == ConsentVerdict::Denied || Outcome.Verdict == ConsentVerdict::TimedOut) {
        bSuspendedNow = CountDenial(Caller.ClientId, Now());
    }
    IConsentPresenter* Close = Presenter;
    Lock.unlock();
    if (Close) {
        Close->ClosePrompt(Id);
        if (bSuspendedNow) {
            YTM_LOG(LogMcp, Warning, "AI client suspended after {} denials", Config.DenialsToSuspend);
            Close->OnClientSuspended(Caller);
        }
    }
    YTM_LOG(LogMcp, Info, "Consent for {}: {}", Proposal.ToolName, ConsentVerdictName(Outcome.Verdict));
    return Outcome;
}

Result<void> ConsentGate::Resolve(const std::uint64_t PromptId, const ConsentChoice Choice) {
    {
        std::scoped_lock Lock(Mutex);
        const auto It = Prompts.find(PromptId);
        if (It == Prompts.end() || It->second.Answer || It->second.bCancelled) {
            return MakeError(ErrorCode::NotFound, "no such prompt");
        }
        if (Choice != ConsentChoice::Deny && Now() - It->second.ShownAt < Config.ButtonLock) {
            return MakeError(ErrorCode::InvalidState, "allow is locked for the first 700 ms");
        }
        if (Choice == ConsentChoice::AllowWithGrant && !It->second.Prompt.bGrantOffered) {
            return MakeError(ErrorCode::InvalidArgument, "no grant was offered for this change");
        }
        It->second.Answer = Choice;
    }
    Changed.notify_all();
    return {};
}

std::optional<ConsentPrompt> ConsentGate::GetPendingPrompt() const {
    std::scoped_lock Lock(Mutex);
    for (const auto& [Id, P] : Prompts) {
        if (!P.Answer && !P.bCancelled) {
            return P.Prompt;
        }
    }
    return std::nullopt;
}

std::vector<ConsentGrant> ConsentGate::ListGrants() const {
    std::scoped_lock Lock(Mutex);
    std::vector<ConsentGrant> Out;
    const Clock::time_point At = Now();
    for (const auto& [Key, State] : Grants) {
        ConsentGrant G = State.Grant;
        int Used = 0;
        for (const auto& [When, Units] : State.Uses) {
            if (At - When < Config.GrantWindow) {
                Used += Units;
            }
        }
        G.UsedUnits = Used;
        Out.push_back(G);
    }
    return Out;
}

void ConsentGate::RevokeGrants(const std::string& ClientId) {
    std::scoped_lock Lock(Mutex);
    std::erase_if(Grants, [&](const auto& Pair) { return Pair.first.first == ClientId; });
}

void ConsentGate::SetAiEnabled(const bool bEnabled) {
    {
        std::scoped_lock Lock(Mutex);
        bAiEnabled = bEnabled;
        if (!bEnabled) {
            Grants.clear();
            for (auto& [Id, P] : Prompts) {
                P.bCancelled = true;
            }
        }
    }
    Changed.notify_all();
}

void ConsentGate::SetClientEnabled(const std::string& ClientId, const bool bEnabled) {
    {
        std::scoped_lock Lock(Mutex);
        if (bEnabled) {
            Disabled.erase(ClientId);
            Suspended.erase(ClientId);
            Denials.erase(ClientId);
        } else {
            Disabled.insert(ClientId);
            std::erase_if(Grants, [&](const auto& Pair) { return Pair.first.first == ClientId; });
            for (auto& [Id, P] : Prompts) {
                if (P.Prompt.Caller.ClientId == ClientId) {
                    P.bCancelled = true;
                }
            }
        }
    }
    Changed.notify_all();
}

bool ConsentGate::IsClientBlocked(const std::string& ClientId) const {
    std::scoped_lock Lock(Mutex);
    return Disabled.contains(ClientId) || Suspended.contains(ClientId);
}

bool ConsentGate::IsClientSuspended(const std::string& ClientId) const {
    std::scoped_lock Lock(Mutex);
    return Suspended.contains(ClientId);
}

void ConsentGate::Reinstate(const std::string& ClientId) {
    std::scoped_lock Lock(Mutex);
    Suspended.erase(ClientId);
    Denials.erase(ClientId);
}

void ConsentGate::CancelAllPending() {
    {
        std::scoped_lock Lock(Mutex);
        for (auto& [Id, P] : Prompts) {
            P.bCancelled = true;
        }
    }
    Changed.notify_all();
}

} // namespace unsignedhx
