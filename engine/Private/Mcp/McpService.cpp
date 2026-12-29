#include "engine/Public/Mcp/McpService.h"

#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/TaskPool.h"
#include "engine/Public/Mcp/OutputSanitizer.h"
#include "engine/Public/Mcp/ShimProtocol.h"
#include "engine/Public/Platform/Win/ProcessIdentity.h" // the pipe transport is Windows-only (ADR-0265)

namespace unsignedhx {

namespace {
    using Json = nlohmann::json;

    std::string ReplyLine(const Json& Reply) { return Reply.dump(-1, ' ', false, Json::error_handler_t::replace); }
} // namespace

McpService::McpService(McpServiceOptions InOptions, const ToolRegistry& InRegistry, std::vector<McpPrompt> InPrompts, McpResourceProvider InResources,
                       ConsentGate& InGate, AiActivityLog& InLog, TaskPool& InPool)
    : Options(std::move(InOptions)), Registry(InRegistry), Prompts(std::move(InPrompts)), Resources(std::move(InResources)), Gate(InGate), Activity(InLog),
      Pool(InPool), Store(Options.PairingFile) {}

McpService::~McpService() { Stop(); }

void McpService::SetPresenter(IMcpServicePresenter* InPresenter) {
    std::scoped_lock Lock(Mutex);
    Presenter = InPresenter;
}

bool McpService::IsRunning() const {
    std::scoped_lock Lock(Mutex);
    return Pipe && Pipe->IsRunning();
}

void McpService::NotifyChanged() {
    IMcpServicePresenter* P = nullptr;
    {
        std::scoped_lock Lock(Mutex);
        P = Presenter;
    }
    if (P) {
        P->OnClientsChanged();
    }
}

Result<void> McpService::Start() {
    if (IsRunning()) {
        return {};
    }
    (void)Store.Load();
    McpPipeCallbacks Callbacks;
    Callbacks.AcceptClient = [this](const ProcessIdentity& Client) {
        // Only the shim we ship may talk to the pipe (before a single byte is read).
        if (!Options.ExpectedShimPath.empty() && !ProcessInfo::SamePath(Client.ImagePath, Options.ExpectedShimPath.wstring())) {
            YTM_LOG(LogMcp, Warning, "Refused an MCP pipe client that isn't the shipped shim");
            return false;
        }
        return true;
    };
    Callbacks.OnConnected = [this](const std::shared_ptr<McpPipeConnection>& Conn) {
        std::scoped_lock Lock(Mutex);
        Connections[Conn->GetId()] = Live{Conn, nullptr, {}, false};
    };
    Callbacks.OnLine = [this](const std::shared_ptr<McpPipeConnection>& Conn, std::string Line) {
        std::shared_ptr<McpSession> Session;
        bool bHandshake = false;
        {
            std::scoped_lock Lock(Mutex);
            const auto It = Connections.find(Conn->GetId());
            if (It == Connections.end()) {
                return;
            }
            bHandshake = !It->second.bHandshakeDone;
            Session = It->second.Session;
        }
        if (bHandshake) {
            Handshake(Conn, Line);
        } else if (Session) {
            Session->HandleMessage(Line);
        }
    };
    Callbacks.OnClosed = [this](const std::shared_ptr<McpPipeConnection>& Conn) {
        Live Gone;
        {
            std::scoped_lock Lock(Mutex);
            const auto It = Connections.find(Conn->GetId());
            if (It == Connections.end()) {
                return;
            }
            Gone = std::move(It->second);
            Connections.erase(It);
        }
        if (Gone.Session) {
            Gone.Session->CancelAll();
            Gone.Session.reset(); // waits for its in-flight calls
            AiActivityEntry E;
            E.ClientId = Gone.Caller.ClientId;
            E.ClientDisplay = Gone.Caller.DisplayName;
            E.Tool = "disconnected";
            E.Outcome = "ok";
            E.Detail = "Disconnected";
            Activity.Add(std::move(E));
        }
        NotifyChanged();
    };
    Callbacks.OnSquatDetected = [this](const std::string& Detail) {
        bSquatted = true;
        IMcpServicePresenter* P = nullptr;
        {
            std::scoped_lock Lock(Mutex);
            P = Presenter;
        }
        if (P) {
            P->OnSecurityAlert(Detail);
        }
    };
    auto Server = std::make_unique<McpPipeServer>(McpPipeOptions{Options.PipeName, 4, ShimProtocol::MaxLineBytes}, std::move(Callbacks));
    bSquatted = false;
    if (Result<void> Started = Server->Start(); !Started) {
        return Started;
    }
    std::scoped_lock Lock(Mutex);
    Pipe = std::move(Server);
    return {};
}

void McpService::Stop() {
    std::unique_ptr<McpPipeServer> Server;
    {
        std::scoped_lock Lock(Mutex);
        Server = std::move(Pipe);
        for (auto& [Id, P] : Pairings) {
            P.bCancelled = true;
        }
    }
    PairingCv.notify_all();
    if (Server) {
        Server->Stop(); // closes connections: OnClosed tears the sessions down
    }
    NotifyChanged();
}

void McpService::DisconnectAll() {
    Gate.CancelAllPending();
    Stop();
    (void)Store.RevokeAll();
    for (const ConsentGrant& G : Gate.ListGrants()) {
        Gate.RevokeGrants(G.ClientId);
    }
    AiActivityEntry E;
    E.Tool = "disconnect_all";
    E.Outcome = "ok";
    E.Detail = "Disconnected every AI client and revoked every pairing";
    Activity.Add(std::move(E));
    YTM_LOG(LogMcp, Info, "Disconnect all AI: listener closed, pairings revoked");
    NotifyChanged();
}

Result<void> McpService::ResolvePairing(const std::uint64_t RequestId, const bool bAllow) {
    {
        std::scoped_lock Lock(Mutex);
        const auto It = Pairings.find(RequestId);
        if (It == Pairings.end() || It->second.bAnswer || It->second.bCancelled) {
            return MakeError(ErrorCode::NotFound, "no such pairing request");
        }
        if (bAllow && std::chrono::steady_clock::now() - It->second.ShownAt < Options.PairingButtonLock) {
            return MakeError(ErrorCode::InvalidState, "allow is locked for the first 700 ms");
        }
        It->second.bAnswer = bAllow;
    }
    PairingCv.notify_all();
    return {};
}

std::vector<McpClientRecord> McpService::ListClients() const { return Store.List(); }

std::vector<McpLiveConnection> McpService::ListConnections() const {
    std::scoped_lock Lock(Mutex);
    std::vector<McpLiveConnection> Out;
    for (const auto& [Id, L] : Connections) {
        Out.push_back({Id, L.Caller.ClientId, L.Caller.DisplayName, L.Session ? L.Session->GetCaller().SelfReportedName : std::string{}});
    }
    return Out;
}

void McpService::CloseClientConnections(const std::string& ClientId) {
    std::vector<std::shared_ptr<McpPipeConnection>> Close;
    {
        std::scoped_lock Lock(Mutex);
        for (auto& [Id, L] : Connections) {
            if (L.Caller.ClientId == ClientId) {
                if (L.Session) {
                    L.Session->CancelAll();
                }
                Close.push_back(L.Connection);
            }
        }
    }
    for (const auto& C : Close) {
        C->Close();
    }
}

Result<void> McpService::SetClientEnabled(const std::string& ClientId, const bool bEnabled) {
    Gate.SetClientEnabled(ClientId, bEnabled);
    Result<void> Saved = Store.SetEnabled(ClientId, bEnabled);
    if (!bEnabled) {
        CloseClientConnections(ClientId);
    }
    NotifyChanged();
    return Saved;
}

Result<void> McpService::RevokeClient(const std::string& ClientId) {
    Gate.RevokeGrants(ClientId);
    Result<void> Done = Store.Revoke(ClientId);
    CloseClientConnections(ClientId);
    NotifyChanged();
    return Done;
}

void McpService::Handshake(const std::shared_ptr<McpPipeConnection>& Conn, const std::string& Line) {
    const auto Deny = [&](const std::string& Message) {
        Conn->Write(ReplyLine({{"status", "denied"}, {"message", Message}}));
        Conn->Close();
    };
    if (Line.size() > ShimProtocol::MaxHandshakeBytes) {
        return Deny("bad hello");
    }
    Result<Json> Hello = ParseJson(Line, JsonLimits{4, ShimProtocol::MaxHandshakeBytes});
    // Type-checked by hand: value() throws type_error on a string here, and this runs on a pipe
    // thread with nothing to catch it (any local process can write a hello).
    const auto HelloVersion = [&]() -> std::optional<std::int64_t> {
        const auto Field = Hello->find("unrecorded_mcp_hello");
        if (Field == Hello->end() || !Field->is_number_integer()) {
            return std::nullopt;
        }
        return Field->get<std::int64_t>();
    };
    if (!Hello || !Hello->is_object() || HelloVersion() != static_cast<std::int64_t>(ShimProtocol::Version)) {
        return Deny("This version of unrecorded-mcp doesn't match the app. Reinstall Unrecorded.");
    }
    const std::string Credential = (*Hello).contains("credential") && (*Hello)["credential"].is_string() ? (*Hello)["credential"].get<std::string>() : std::string{};

    // The client's identity is the program that started the shim, verified here, never self-reported.
    std::optional<ProcessIdentity> Parent = ProcessInfo::Parent(Conn->GetClient());
    if (!Parent || Parent->UserSid != Conn->GetClient().UserSid || Parent->SessionId != Conn->GetClient().SessionId) {
        return Deny("Unrecorded couldn't verify which program started unrecorded-mcp.");
    }
    const SignerInfo Signer = ProcessInfo::VerifySigner(Parent->ImagePath);
    const std::string Image = ProcessInfo::ToUtf8(Parent->ImagePath);
    const std::string SignerText = Signer.bVerified ? Mcp::SanitizeText(Signer.Subject, 80) : "unsigned";
    const std::string Display = Mcp::SanitizeText(ProcessInfo::ToUtf8(ProcessInfo::FileName(Parent->ImagePath)), 80) + " (" + SignerText + ")";

    McpClientRecord Record;
    std::string IssuedCredential;
    switch (Store.Find(Credential, Image, Record)) {
    case McpPairingStore::MatchKind::Paired:
        // A paired program whose signer changed (an update, or a swapped binary) pairs again.
        if (Record.Thumbprint != Signer.Thumbprint) {
            Record = {};
            break;
        }
        if (!Record.bEnabled) {
            return Deny("This AI client is switched off in Unrecorded (Settings > AI).");
        }
        break;
    case McpPairingStore::MatchKind::WrongImage: {
        // A signed client that updated itself into a new versioned folder (Claude Code keeps one
        // per version): same signer thumbprint and same file name keep the pairing, at the new path.
        const std::string OldName = ProcessInfo::ToUtf8(ProcessInfo::FileName(ProcessInfo::FromUtf8(Record.ImagePath)));
        const std::string NewName = ProcessInfo::ToUtf8(ProcessInfo::FileName(Parent->ImagePath));
        if (Signer.bVerified && !Record.Thumbprint.empty() && Record.Thumbprint == Signer.Thumbprint && OldName == NewName) {
            (void)Store.UpdateImage(Record.ClientId, Image);
            Record.ImagePath = Image;
            if (!Record.bEnabled) {
                return Deny("This AI client is switched off in Unrecorded (Settings > AI).");
            }
            break;
        }
        YTM_LOG(LogMcp, Warning, "A pairing credential was presented by a different program; refused");
        IMcpServicePresenter* P = nullptr;
        {
            std::scoped_lock Lock(Mutex);
            P = Presenter;
        }
        if (P) {
            P->OnSecurityAlert("A program (" + Display + ") tried to use another AI client's Unrecorded pairing. It was refused.");
        }
        return Deny("This pairing belongs to a different program.");
    }
    case McpPairingStore::MatchKind::Unknown: break;
    }

    if (Record.ClientId.empty()) {
        // Pairing: ask the user, Deny by default, timeout = deny.
        IMcpServicePresenter* P = nullptr;
        std::uint64_t RequestId = 0;
        McpPairingRequest Request{0, Display, Image, SignerText, Signer.bVerified};
        {
            std::scoped_lock Lock(Mutex);
            P = Presenter;
            if (!P) {
                return Deny("Pairing needs the Unrecorded window.");
            }
            for (const auto& [Id, Pending] : Pairings) {
                if (Pending.Request.ImagePath == Image) {
                    return Deny("A pairing request from this program is already waiting in Unrecorded.");
                }
            }
            RequestId = NextPairingId++;
            Request.RequestId = RequestId;
            Pairings[RequestId] = PendingPairing{Request, std::chrono::steady_clock::now(), std::nullopt, false};
        }
        P->ShowPairing(Request);
        bool bAllowed = false;
        {
            std::unique_lock Lock(Mutex);
            Pairings[RequestId].ShownAt = std::chrono::steady_clock::now();
            PairingCv.wait_for(Lock, Options.PairingTimeout, [&] {
                const auto It = Pairings.find(RequestId);
                return It == Pairings.end() || It->second.bAnswer.has_value() || It->second.bCancelled || !Pipe;
            });
            const auto It = Pairings.find(RequestId);
            bAllowed = It != Pairings.end() && !It->second.bCancelled && It->second.bAnswer.value_or(false);
            Pairings.erase(RequestId);
        }
        P->ClosePairing(RequestId);
        AiActivityEntry E;
        E.ClientDisplay = Display;
        E.Tool = "pairing";
        E.Outcome = bAllowed ? "allowed" : "denied";
        E.Detail = bAllowed ? "Paired a new AI client" : "Refused a new AI client";
        if (!bAllowed) {
            Activity.Add(std::move(E));
            return Deny("Unrecorded didn't allow this AI client.");
        }
        auto Paired = Store.Pair(Display, Image, SignerText, Signer.Thumbprint);
        if (!Paired) {
            return Deny("Unrecorded couldn't save the pairing.");
        }
        Record = Paired->first;
        IssuedCredential = Paired->second;
        E.ClientId = Record.ClientId;
        Activity.Add(std::move(E));
        Gate.SetClientEnabled(Record.ClientId, true);
    }

    AiCaller Caller{Record.ClientId, Record.DisplayName, Image, SignerText, {}, AiCallerKind::External};
    auto Session = std::make_shared<McpSession>(Options.Server, Registry, Prompts, Resources, Pool, Caller,
                                                [Weak = std::weak_ptr<McpPipeConnection>(Conn)](std::string Message) {
                                                    if (auto C = Weak.lock()) {
                                                        C->Write(Message);
                                                    }
                                                });
    {
        std::scoped_lock Lock(Mutex);
        const auto It = Connections.find(Conn->GetId());
        if (It == Connections.end()) {
            return; // the client left while we waited
        }
        It->second.Session = Session;
        It->second.Caller = Caller;
        It->second.bHandshakeDone = true;
    }
    Json Reply = {{"status", IssuedCredential.empty() ? "ok" : "paired"}, {"client_id", Record.ClientId}};
    if (!IssuedCredential.empty()) {
        Reply["credential"] = IssuedCredential;
    }
    Conn->Write(ReplyLine(Reply));
    Store.Touch(Record.ClientId);
    AiActivityEntry E;
    E.ClientId = Record.ClientId;
    E.ClientDisplay = Record.DisplayName;
    E.Tool = "connected";
    E.Outcome = "ok";
    E.Detail = "Connected";
    Activity.Add(std::move(E));
    YTM_LOG(LogMcp, Info, "MCP client connected ({})", IssuedCredential.empty() ? "paired before" : "newly paired");
    NotifyChanged();
}

} // namespace unsignedhx
