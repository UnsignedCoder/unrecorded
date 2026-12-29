#include "engine/Public/Connect/ConnectClient.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <random>
#include <set>

#include "engine/Public/Connect/ConnectCrypto.h"
#include "engine/Public/Connect/ConnectDevices.h"
#include "engine/Public/Connect/ConnectGroupStore.h"
#include "engine/Public/Connect/ConnectHandoff.h"
#include "engine/Public/Connect/ConnectProtocol.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Crypto/AesGcm.h"
#include "engine/Public/Crypto/SecureMemory.h"
#include "engine/Public/Jam/ClockSync.h"
#include "engine/Public/Jam/JamIdentity.h"
#include "engine/Public/Jam/JamLink.h"
#include "engine/Public/Jam/JamProtocol.h"
#include "engine/Public/Jam/JamServerAuth.h"
#include "engine/Public/Jam/JamTransport.h"

namespace unsignedhx {

namespace {
    double SteadyMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

    std::int64_t WallMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    /** Where the current socket is. */
    enum class Phase : std::uint8_t {
        /** No socket (no group, or between attempts). */
        Idle,
        /** Waiting for challenge. */
        Handshake,
        /** server_auth sent to a pinned server. */
        AwaitProof,
        /** hello / pair_hello sent. */
        AwaitWelcome,
        /** Member socket live. */
        Live,
        /** Joiner socket live (pairing). */
        Pairing,
        /** Socket lost; reconnect at ReconnectAtMs. */
        Backoff,
    };

    /** What the next (or current) socket is for. */
    enum class Mode : std::uint8_t { Member, Joiner };

    /** A short random id for commands and transfers ([A-Za-z0-9_-]). */
    std::string ShortId(std::mt19937& Random) {
        static constexpr std::string_view Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
        std::uniform_int_distribution<std::size_t> Pick(0, Alphabet.size() - 1);
        std::string Out;
        for (int I = 0; I < 12; ++I) {
            Out += Alphabet[Pick(Random)];
        }
        return Out;
    }

    std::string PairEndedText(const std::string& Reason, const bool bInviter) {
        if (Reason == "expired") return bInviter ? "The code expired. Ask for a new one." : "That took too long. Ask for a new code.";
        if (Reason == "declined") return "The other device said no.";
        if (Reason == "peer_left") return bInviter ? "The new device gave up." : "The other device went away.";
        if (Reason == "replaced") return "A new code replaced this one.";
        return "Pairing stopped.";
    }
} // namespace

/** One frame (or the close) from a reader thread. */
struct ConnectClient::Inbound {
    /** Connection generation it belongs to. */
    std::uint64_t Generation = 0;
    /** The message, or a close. */
    JamWsMessage Message;
};

/** Connect-thread state. */
struct ConnectClient::State {
    // --- Configuration ---
    JamServerPlan Plan;
    std::string DeviceName;
    ConnectDeviceType DeviceType = ConnectDeviceType::Desktop;
    int Volume = 100;
    bool bMuted = false;

    // --- Group ---
    std::optional<ConnectGroupRecord> Group;
    ConnectGroupKeys Keys;
    JamServerTarget Target;
    JamServerAddress Address;
    std::optional<JamServerAuthResult> Verified;

    // --- Connection ---
    Phase Stage = Phase::Idle;
    Mode SocketMode = Mode::Member;
    std::unique_ptr<IJamWebSocket> Socket;
    std::jthread Reader;
    std::uint64_t Generation = 0;
    std::uint64_t ClientSeq = 0;
    std::string ChallengeNonce;
    std::string PendingNonce;
    double HandshakeDeadlineMs = 0.0;
    double LastReceiveMs = 0.0;
    double LastKeepAliveMs = 0.0;
    bool bEverConnected = false;
    int ReconnectAttempt = 0;
    double ReconnectAtMs = 0.0;
    std::mt19937 Random{std::random_device{}()};

    // --- Clock ---
    ClockSync Clock;
    std::uint32_t NextPingId = 1;
    std::map<std::uint32_t, double> PendingPings;
    int PingBurstLeft = 0;
    double NextPingMs = 0.0;
    double NextRefreshMs = 0.0;

    // --- Group state ---
    std::string SelfId;
    ConnectDeviceTable Devices;
    ConnectReplayGuard Replay;
    std::string Boot;
    std::uint64_t BoxCounter = 0;
    bool bSelfActive = false;
    std::uint64_t SelfEpoch = 0;
    std::string LastAuthority;
    bool bLastRemoteAuthority = false;
    double NextPresenceMs = 0.0;
    double LastPresenceSentMs = 0.0;
    bool bPresenceDirty = true;
    ConnectPresence LastPresence;
    std::uint64_t LastQueueRevision = 0;
    std::vector<ConnectQueueEntry> RemoteQueue;
    std::string RemoteQueueFrom;

    // --- Pairing ---
    ConnectPairingState Pairing;
    std::unique_ptr<ConnectInviterPairing> Inviter;
    std::unique_ptr<ConnectJoinerPairing> Joiner;
    std::string JoinCode;
    std::vector<JamServerTarget> JoinCandidates;
    std::size_t JoinIndex = 0;
    bool bPairAfterWelcome = false;

    // --- Removal / rekey ---
    std::optional<ConnectGroupRecord> RekeyTo;
    std::set<std::string> RekeyWaiting;
    double RekeyDeadlineMs = 0.0;
    std::string PendingRemoval;
    bool bExpectRetire = false;

    // --- Transfer, sender side ---
    std::string OutXfer;
    std::string OutTo;
    double OutDeadlineMs = 0.0;
    std::uint64_t OutEpoch = 0;
    /** Fade: starts at this local time (0 = none). */
    double FadeStartLocalMs = 0.0;
    std::int64_t FadeLengthMs = ConnectHandoff::FadeMs;

    // --- Transfer, target side ---
    std::string InXfer;
    std::string InFrom;
    std::string InVideoId;
    std::uint64_t InEpoch = 0;
    double InDeadlineMs = 0.0;
    bool bInReadySent = false;
    /** Start at this local time (0 = not committed). */
    double InStartLocalMs = 0.0;
    std::int64_t InStartAtServerMs = 0;
    std::int64_t InPosMs = 0;
    bool bInPlaying = true;
    /** No local claim before this (a handoff stop or a lost authority is still settling in the player). */
    double ClaimHoldUntilMs = 0.0;

    /** Run's command table (Connect thread only). */
    void* HooksPtr = nullptr;
};

ConnectClient::ConnectClient(ConnectClientOptions InOptions) : Options(std::move(InOptions)), S(std::make_unique<State>()) {
    S->DeviceName = Options.DeviceName;
    S->DeviceType = Options.DeviceType;
    Thread = std::jthread([this](std::stop_token Token) { Run(std::move(Token)); });
}

ConnectClient::~ConnectClient() {
    Thread.request_stop();
    QueueCv.notify_all();
    if (Thread.joinable()) {
        Thread.join();
    }
}

void ConnectClient::Post(std::function<void()> Work) {
    {
        std::scoped_lock Lock(QueueMutex);
        Queue.push_back(std::move(Work));
    }
    QueueCv.notify_all();
}

ConnectSnapshot ConnectClient::GetSnapshot() const {
    std::scoped_lock Lock(SnapshotMutex);
    return Snapshot;
}

// The public commands only queue a closure for the Connect thread; Run defines what they do
// (the Hooks it points State::HooksPtr at before it takes any work from the queue).
namespace {
    struct Hooks {
        std::function<void(JamServerPlan)> Start;
        std::function<void()> AddDevice, CancelPairing, ApprovePairing, DeclinePairing, DismissPairing, LeaveGroup, Drop;
        std::function<void(const std::string&)> JoinWithCode, RemoveDevice, TransferTo, RequestQueue;
        std::function<void(const std::string&, ConnectCommand)> SendCommand;
        std::function<void(std::string, ConnectDeviceType)> SetDeviceInfo;
        std::function<void(int, bool)> SetLocalVolume;
    };
} // namespace


void ConnectClient::Start(JamServerPlan Plan) {
    Post([this, P = std::move(Plan)]() mutable {
        if (auto* H = static_cast<Hooks*>(S->HooksPtr)) H->Start(std::move(P));
    });
}
void ConnectClient::SetDeviceInfo(std::string Name, ConnectDeviceType Type) {
    Post([this, N = std::move(Name), Type]() mutable {
        if (auto* H = static_cast<Hooks*>(S->HooksPtr)) H->SetDeviceInfo(std::move(N), Type);
    });
}
void ConnectClient::SetLocalVolume(const int Volume, const bool bMuted) {
    Post([this, Volume, bMuted] {
        if (auto* H = static_cast<Hooks*>(S->HooksPtr)) H->SetLocalVolume(Volume, bMuted);
    });
}
void ConnectClient::AddDevice() {
    Post([this] {
        if (auto* H = static_cast<Hooks*>(S->HooksPtr)) H->AddDevice();
    });
}
void ConnectClient::CancelPairing() {
    Post([this] {
        if (auto* H = static_cast<Hooks*>(S->HooksPtr)) H->CancelPairing();
    });
}
void ConnectClient::ApprovePairing() {
    Post([this] {
        if (auto* H = static_cast<Hooks*>(S->HooksPtr)) H->ApprovePairing();
    });
}
void ConnectClient::DeclinePairing() {
    Post([this] {
        if (auto* H = static_cast<Hooks*>(S->HooksPtr)) H->DeclinePairing();
    });
}
void ConnectClient::DismissPairing() {
    Post([this] {
        if (auto* H = static_cast<Hooks*>(S->HooksPtr)) H->DismissPairing();
    });
}
void ConnectClient::JoinWithCode(const std::string& Code) {
    Post([this, Code] {
        if (auto* H = static_cast<Hooks*>(S->HooksPtr)) H->JoinWithCode(Code);
    });
}
void ConnectClient::RemoveDevice(const std::string& DeviceId) {
    Post([this, DeviceId] {
        if (auto* H = static_cast<Hooks*>(S->HooksPtr)) H->RemoveDevice(DeviceId);
    });
}
void ConnectClient::LeaveGroup() {
    Post([this] {
        if (auto* H = static_cast<Hooks*>(S->HooksPtr)) H->LeaveGroup();
    });
}
void ConnectClient::TransferTo(const std::string& DeviceId) {
    Post([this, DeviceId] {
        if (auto* H = static_cast<Hooks*>(S->HooksPtr)) H->TransferTo(DeviceId);
    });
}
void ConnectClient::SendCommand(const std::string& DeviceId, ConnectCommand Command) {
    Post([this, DeviceId, C = std::move(Command)]() mutable {
        if (auto* H = static_cast<Hooks*>(S->HooksPtr)) H->SendCommand(DeviceId, std::move(C));
    });
}
void ConnectClient::RequestQueue(const std::string& DeviceId) {
    Post([this, DeviceId] {
        if (auto* H = static_cast<Hooks*>(S->HooksPtr)) H->RequestQueue(DeviceId);
    });
}
void ConnectClient::DropConnectionForTest() {
    Post([this] {
        if (auto* H = static_cast<Hooks*>(S->HooksPtr)) H->Drop();
    });
}

void ConnectClient::Run(std::stop_token Token) {
    State& St = *S;
    IConnectPlayer* const Player = Options.Player;
    Hooks H;
    St.HooksPtr = &H;
    bool bDirty = true;

    // ---------------------------------------------------------------- helpers
    const auto Notify = [this](std::string Text, const bool bError) {
        if (Options.Events.OnNotice) {
            Options.Events.OnNotice(ConnectNotice{.Text = std::move(Text), .bError = bError});
        }
    };

    const auto ServerNow = [&]() -> std::int64_t { return static_cast<std::int64_t>(std::llround(St.Clock.ServerNow(SteadyMs()))); };

    const auto TargetFor = [&](const std::string& Url) -> JamServerTarget {
        for (const JamServerTarget& T : St.Plan.Servers) {
            if (T.Url == Url) {
                return T;
            }
        }
        for (const JamBuiltinServer& B : JamServers::Builtins()) {
            if (B.Url == Url) {
                return JamServerTarget{.Url = Url, .Label = std::string(B.Label), .Trust = JamServers::TrustFor(B)};
            }
        }
        return JamServerTarget{.Url = Url, .Label = Url, .Trust = {}};
    };

    const auto Send = [&](const std::string_view Type, const nlohmann::json& Payload) -> bool {
        if (!St.Socket) {
            return false;
        }
        Result<std::string> Frame = ConnectProtocol::BuildClientFrame(Type, Payload, ++St.ClientSeq, WallMs());
        if (!Frame) {
            YTM_LOG(LogConnect, Warning, "Not sending {}: {}", Type, Frame.error().Message);
            return false;
        }
        if (Result<void> Sent = St.Socket->SendText(*Frame); !Sent) {
            YTM_LOG(LogConnect, Info, "Send {} failed: {}", Type, Sent.error().Message);
            return false;
        }
        return true;
    };

    /** Seals and relays one message (To "" = every other device). */
    const auto SendBox = [&](const std::string_view Kind, const nlohmann::json& Body, const std::string& To) -> bool {
        if (St.Stage != Phase::Live || St.SelfId.empty()) {
            return false;
        }
        if (Result<void> Ok = ConnectProtocol::ValidateE2eBody(Kind, Body); !Ok) {
            YTM_LOG(LogConnect, Warning, "Not sending {}: {}", Kind, Ok.error().Message);
            return false;
        }
        const std::string Plain = ConnectCrypto::Envelope(St.Boot, ++St.BoxCounter, ServerNow(), Kind, Body);
        Result<nlohmann::json> Box = ConnectCrypto::Seal(St.Keys.BoxKey, ConnectCrypto::BoxAad(St.Keys.GroupId, St.SelfId, To), Plain);
        if (!Box) {
            return false;
        }
        nlohmann::json Payload = {{"box", *Box}};
        if (!To.empty()) {
            Payload["to"] = To;
        }
        return Send("relay", Payload);
    };

    const auto LocalState = [&]() -> ConnectLocalState { return Player ? Player->GetLocalState() : ConnectLocalState{}; };

    const auto BuildPresence = [&]() -> ConnectPresence {
        const ConnectLocalState L = LocalState();
        ConnectPresence P;
        P.Name = St.DeviceName;
        P.Type = St.DeviceType;
        P.bCanPlay = Player != nullptr;
        P.bActive = St.bSelfActive;
        P.Epoch = St.SelfEpoch;
        P.State = L.State;
        P.Now = L.Now;
        P.PosMs = L.PositionMs;
        P.AtServerMs = ServerNow();
        P.DurationMs = L.DurationMs;
        P.Volume = St.Volume;
        P.bMuted = St.bMuted;
        P.bShuffle = L.bShuffle;
        P.Repeat = L.Repeat;
        P.QueueLen = L.QueueLen;
        return P;
    };

    const auto SendPresence = [&] {
        const ConnectPresence P = BuildPresence();
        if (SendBox("presence", ConnectProtocol::EncodePresence(P), {})) {
            St.LastPresence = P;
            St.LastPresenceSentMs = SteadyMs();
            St.NextPresenceMs = St.LastPresenceSentMs + static_cast<double>(Options.PresenceEvery.count());
            St.bPresenceDirty = false;
        }
    };

    const auto SendPing = [&] {
        const double T0 = SteadyMs();
        const std::uint32_t Id = St.NextPingId++;
        if (St.NextPingId == 0) {
            St.NextPingId = 1;
        }
        St.PendingPings[Id] = T0;
        while (St.PendingPings.size() > 32) {
            St.PendingPings.erase(St.PendingPings.begin());
        }
        Send("ping", {{"ping_id", Id}, {"client_ts", std::floor(T0 * 1000.0) / 1000.0}});
    };

    const auto CloseSocket = [&](const std::uint16_t Code) {
        if (St.Socket) {
            St.Socket->Close(Code);
            St.Socket->Abort();
        }
        if (St.Reader.joinable()) {
            St.Reader.join();
        }
        St.Socket.reset();
        ++St.Generation;
    };

    const auto ClearTransfers = [&](const bool bRestoreGain) {
        St.OutXfer.clear();
        St.OutTo.clear();
        St.InXfer.clear();
        St.InFrom.clear();
        St.InStartLocalMs = 0.0;
        St.bInReadySent = false;
        if (St.FadeStartLocalMs > 0.0 && bRestoreGain && Player) {
            Player->SetFadeGain(1.0f);
        }
        St.FadeStartLocalMs = 0.0;
        bDirty = true;
    };

    const auto SetPairing = [&](const ConnectPairingStage Stage, std::string Message) {
        St.Pairing.Stage = Stage;
        St.Pairing.Message = std::move(Message);
        if (Stage == ConnectPairingStage::Done || Stage == ConnectPairingStage::Failed || Stage == ConnectPairingStage::None) {
            St.Pairing.Code.clear();
            St.Pairing.QrText.clear();
            St.Pairing.Sas.clear();
            St.Inviter.reset();
            St.Joiner.reset();
        }
        bDirty = true;
    };

    /** Takes a group record in: derives the keys, picks the server. */
    const auto AdoptGroup = [&](ConnectGroupRecord Record) -> bool {
        Result<ConnectGroupKeys> Keys = ConnectCrypto::DeriveGroup(Record.Secret);
        Result<JamServerAddress> Address = JamLink::ParseServerUrl(Record.ServerUrl);
        if (!Keys || !Address) {
            YTM_LOG(LogConnect, Warning, "Connect group unusable: {}", !Keys ? Keys.error().Message : Address.error().Message);
            return false;
        }
        St.Keys.Wipe();
        St.Keys = std::move(*Keys);
        St.Address = *Address;
        St.Target = TargetFor(Record.ServerUrl);
        if (St.Group) {
            St.Group->Wipe();
        }
        St.Group = std::move(Record);
        St.Verified.reset();
        St.Devices.Clear();
        St.Replay.Clear();
        St.SelfId.clear();
        bDirty = true;
        return true;
    };

    const auto SaveGroup = [&] {
        if (!St.Group || Options.GroupFile.empty()) {
            return;
        }
        if (Result<void> Saved = ConnectGroupStore::Save(Options.GroupFile, *St.Group); !Saved) {
            YTM_LOG(LogConnect, Warning, "Couldn't save the Connect group: {}", Saved.error().Message);
        }
    };

    const auto OpenSocket = [&](const Mode For) -> bool {
        CloseSocket(1000);
        St.SocketMode = For;
        const std::string Url = St.Address.WebSocketUrl("/v1/connect/ws");
        Result<std::unique_ptr<IJamWebSocket>> Opened = Options.Transport->Connect(Url, Options.ConnectTimeout);
        if (!Opened) {
            YTM_LOG(LogConnect, Info, "Connect socket failed: {}", Opened.error().Message);
            return false;
        }
        St.Socket = std::move(*Opened);
        St.ClientSeq = 0;
        St.PendingPings.clear();
        St.Stage = Phase::Handshake;
        St.HandshakeDeadlineMs = SteadyMs() + 10'000.0;
        St.LastReceiveMs = SteadyMs();
        const std::uint64_t Gen = ++St.Generation;
        IJamWebSocket* Raw = St.Socket.get();
        St.Reader = std::jthread([this, Raw, Gen](std::stop_token) {
            for (;;) {
                Result<JamWsMessage> Got = Raw->Receive(ConnectProtocol::MaxInboundFrameBytes);
                auto Item = std::make_unique<Inbound>();
                Item->Generation = Gen;
                if (!Got) {
                    Item->Message.bClosed = true;
                    Item->Message.CloseCode = 1006;
                } else {
                    Item->Message = std::move(*Got);
                }
                const bool bClosed = Item->Message.bClosed;
                {
                    std::scoped_lock Lock(QueueMutex);
                    Inbox.push_back(std::move(Item));
                }
                QueueCv.notify_all();
                if (bClosed) {
                    return;
                }
            }
        });
        bDirty = true;
        return true;
    };

    const auto ScheduleReconnect = [&] {
        CloseSocket(1000);
        if (!St.Group) {
            St.Stage = Phase::Idle;
            bDirty = true;
            return;
        }
        const double Base = std::min(30'000.0, 500.0 * std::pow(2.0, std::min(St.ReconnectAttempt, 8)));
        std::uniform_real_distribution<double> Jitter(0.7, 1.3);
        St.ReconnectAtMs = SteadyMs() + Base * Jitter(St.Random);
        ++St.ReconnectAttempt;
        St.Stage = Phase::Backoff;
        St.SelfId.clear();
        St.Devices.Clear();
        bDirty = true;
    };

    const auto ConnectMember = [&] {
        St.SocketMode = Mode::Member;
        St.ReconnectAttempt = 0;
        if (!OpenSocket(Mode::Member)) {
            ScheduleReconnect();
        }
    };

    const auto ForgetGroup = [&](const std::string& Why) {
        if (St.Stage == Phase::Live) {
            Send("leave", nlohmann::json::object());
        }
        CloseSocket(1000);
        St.Stage = Phase::Idle;
        if (St.Group) {
            St.Group->Wipe();
        }
        St.Group.reset();
        St.Keys.Wipe();
        St.Devices.Clear();
        St.SelfId.clear();
        St.bSelfActive = false;
        ClearTransfers(true);
        if (!Options.GroupFile.empty()) {
            (void)ConnectGroupStore::Remove(Options.GroupFile);
        }
        if (!Why.empty()) {
            Notify(Why, true);
        }
        bDirty = true;
    };

    /** Starts redeeming the code on the next candidate server. */
    const auto TryNextJoinServer = [&]() -> bool {
        while (St.JoinIndex < St.JoinCandidates.size()) {
            const JamServerTarget T = St.JoinCandidates[St.JoinIndex++];
            Result<JamServerAddress> Address = JamLink::ParseServerUrl(T.Url);
            if (!Address) {
                continue;
            }
            St.Joiner = std::make_unique<ConnectJoinerPairing>();
            St.Address = *Address;
            St.Target = T;
            St.Verified.reset();
            if (OpenSocket(Mode::Joiner)) {
                return true;
            }
        }
        return false;
    };

    /** Back to the group we had (after a failed join), or to nothing. */
    const auto RestoreAfterJoin = [&] {
        St.Joiner.reset();
        St.JoinCode.clear();
        CloseSocket(1000);
        if (St.Group) {
            Result<JamServerAddress> Address = JamLink::ParseServerUrl(St.Group->ServerUrl);
            if (Address) {
                St.Address = *Address;
                St.Target = TargetFor(St.Group->ServerUrl);
                ConnectMember();
                return;
            }
        }
        St.Stage = Phase::Idle;
    };

    const auto SendHello = [&] {
        bool bOk = false;
        if (St.SocketMode == Mode::Member) {
            bOk = Send("hello", {{"connect", ConnectProtocol::Version},
                                 {"group_token", St.Keys.Token},
                                 {"public_key", Options.Identity->GetPublicKey()},
                                 {"signature", Options.Identity->SignConnectHello(St.ChallengeNonce)}});
        } else if (St.Joiner) {
            Result<std::string> Commitment = St.Joiner->Begin();
            bOk = Commitment && Send("pair_hello", {{"connect", ConnectProtocol::Version}, {"code", St.JoinCode}, {"commitment", *Commitment}});
        }
        if (!bOk) {
            ScheduleReconnect();
            return;
        }
        St.Stage = Phase::AwaitWelcome;
        bDirty = true;
    };

    /** Claims the authority (local playback started, a transfer landed here, play_here). */
    const auto Claim = [&](const std::uint64_t AtLeast) {
        St.SelfEpoch = std::max({St.SelfEpoch + 1, St.Devices.MaxEpoch() + 1, AtLeast});
        St.bSelfActive = true;
        St.bPresenceDirty = true;
        bDirty = true;
    };

    // ---------------------------------------------------------------- transfers
    /** We are the authority: offer playback to To. */
    const auto BeginOffer = [&](const std::string& XferId, const std::string& To) {
        const ConnectRemoteDevice* D = St.Devices.Find(To);
        if (!D || !D->Presence || !D->Presence->bCanPlay) {
            Notify("That device can't play right now.", true);
            return;
        }
        const ConnectLocalState L = LocalState();
        if (!L.Now) {
            Notify("Nothing is playing to move.", true);
            return;
        }
        int Index = 0;
        int Total = 0;
        const std::vector<ConnectQueueEntry> Items = Player->GetQueueFromCurrent(100, Index, Total);
        nlohmann::json Tracks = nlohmann::json::array();
        for (const ConnectQueueEntry& E : Items) {
            Tracks.push_back(ConnectProtocol::EncodeTrack(E.Track));
        }
        if (Tracks.empty()) {
            Tracks.push_back(ConnectProtocol::EncodeTrack(*L.Now));
        }
        St.OutXfer = XferId;
        St.OutTo = To;
        St.OutEpoch = std::max(St.SelfEpoch, St.Devices.MaxEpoch()) + 1;
        St.OutDeadlineMs = SteadyMs() + ConnectHandoff::ReadyTimeoutMs;
        const nlohmann::json Offer = {{"xfer_id", XferId},
                                      {"epoch", St.OutEpoch},
                                      {"items", Tracks},
                                      {"pos_ms", std::clamp<std::int64_t>(L.PositionMs, 0, 86'400'000)},
                                      {"playing", L.State == ConnectPlayState::Playing || L.State == ConnectPlayState::Loading},
                                      {"shuffle", L.bShuffle},
                                      {"repeat", ToWire(L.Repeat)},
                                      {"volume", std::clamp(St.Volume, 0, 100)},
                                      {"context", ConnectProtocol::EncodeContext(Player->GetContext())}};
        if (!SendBox("transfer_offer", Offer, To)) {
            St.OutXfer.clear();
            Notify("Couldn't reach that device.", true);
            return;
        }
        YTM_LOG(LogConnect, Info, "Transfer {} offered", XferId);
        bDirty = true;
    };

    const auto OnTransferReady = [&](const std::string& From, const nlohmann::json& B) {
        if (B["xfer_id"].get<std::string>() != St.OutXfer || From != St.OutTo || !Player) {
            return;
        }
        const ConnectLocalState L = LocalState();
        const bool bPlaying = L.State == ConnectPlayState::Playing || L.State == ConnectPlayState::Loading;
        const ConnectHandoff::CommitPlan Plan =
            ConnectHandoff::PlanCommit(ServerNow(), L.PositionMs, bPlaying, B["lead_ms"].get<std::int64_t>(), St.Clock.GetBestRttMs(), L.DurationMs);
        const nlohmann::json Commit = {{"xfer_id", St.OutXfer},           {"epoch", St.OutEpoch}, {"start_at_server_ms", Plan.StartAtServerMs},
                                       {"pos_ms", Plan.PosMs},             {"playing", bPlaying},  {"fade_ms", bPlaying ? ConnectHandoff::FadeMs : 0}};
        if (!SendBox("transfer_commit", Commit, St.OutTo)) {
            St.OutXfer.clear();
            return;
        }
        // The authority passes now: the target's epoch is higher, and we stop at the switch.
        St.bSelfActive = false;
        St.SelfEpoch = St.OutEpoch;
        St.FadeLengthMs = bPlaying ? ConnectHandoff::FadeMs : 0;
        St.FadeStartLocalMs = std::max(SteadyMs(), St.Clock.ToLocal(static_cast<double>(Plan.StartAtServerMs)));
        St.OutXfer.clear();
        St.bPresenceDirty = true;
        bDirty = true;
        YTM_LOG(LogConnect, Info, "Transfer committed: switch in {} ms", static_cast<long long>(Plan.StartAtServerMs - ServerNow()));
    };

    const auto OnTransferOffer = [&](const std::string& From, const nlohmann::json& B) {
        const std::string Xfer = B["xfer_id"].get<std::string>();
        if (!Player) {
            SendBox("transfer_abort", {{"xfer_id", Xfer}, {"reason", "cannot_play"}}, From);
            return;
        }
        if (!St.InXfer.empty()) {
            SendBox("transfer_abort", {{"xfer_id", Xfer}, {"reason", "busy"}}, From);
            return;
        }
        std::vector<JamTrack> Items;
        for (const nlohmann::json& T : B["items"]) {
            Items.push_back(ConnectProtocol::DecodeTrack(T));
        }
        St.InXfer = Xfer;
        St.InFrom = From;
        St.InVideoId = Items.front().VideoId;
        St.InEpoch = B["epoch"].get<std::uint64_t>();
        St.InDeadlineMs = SteadyMs() + ConnectHandoff::ReadyTimeoutMs;
        St.bInReadySent = false;
        St.InStartLocalMs = 0.0;
        St.bInPlaying = B["playing"].get<bool>();
        const ConnectQueueContext Context = B.contains("context") ? ConnectProtocol::DecodeContext(B["context"]) : ConnectQueueContext{};
        // Pre-resolve: load paused where the sender will be about when we start.
        const std::int64_t Ahead = St.bInPlaying ? Options.TargetLeadMs + 500 : 0;
        Player->PrepareTransfer(Items, B["pos_ms"].get<std::int64_t>() + Ahead, B["shuffle"].get<bool>(), RepeatFromWire(B["repeat"].get<std::string>()), Context);
        YTM_LOG(LogConnect, Info, "Transfer {} incoming: loading", Xfer);
        bDirty = true;
    };

    const auto OnTransferCommit = [&](const std::string& From, const nlohmann::json& B) {
        if (B["xfer_id"].get<std::string>() != St.InXfer || From != St.InFrom || !Player) {
            return;
        }
        St.InStartAtServerMs = B["start_at_server_ms"].get<std::int64_t>();
        St.InPosMs = B["pos_ms"].get<std::int64_t>();
        St.bInPlaying = B["playing"].get<bool>();
        const std::uint64_t Epoch = B["epoch"].get<std::uint64_t>();
        Player->Seek(St.InPosMs); // still paused: lands on the exact frame before the start
        St.InStartLocalMs = std::max(SteadyMs(), St.Clock.ToLocal(static_cast<double>(St.InStartAtServerMs)));
        Claim(Epoch);
        St.SelfEpoch = std::max(St.SelfEpoch, Epoch);
        bDirty = true;
    };

    // ---------------------------------------------------------------- commands
    const auto Execute = [&](const std::string& From, const nlohmann::json& B) {
        const std::string CmdId = B["cmd_id"].get<std::string>();
        const ConnectCommand C = ConnectProtocol::DecodeCommand(B);
        const auto Result_ = [&](const bool bOk, const std::string_view Error) {
            nlohmann::json R = {{"cmd_id", CmdId}, {"ok", bOk}};
            if (!bOk) {
                R["error"] = Error;
            }
            SendBox("command_result", R, From);
        };
        if (!Player) {
            return Result_(false, "unavailable");
        }
        if (C.Action == "play_here") {
            if (C.Tracks.empty()) {
                return Result_(false, "bad_request");
            }
            Player->PlayTracks(C.Tracks, C.Index, C.Context.value_or(ConnectQueueContext{}));
            Claim(0);
            return Result_(true, {});
        }
        if (!St.bSelfActive) {
            return Result_(false, "not_active");
        }
        bool bOk = true;
        const ConnectLocalState L = LocalState();
        if (C.Action == "play") Player->Play();
        else if (C.Action == "pause") Player->Pause();
        else if (C.Action == "toggle") (L.State == ConnectPlayState::Playing ? Player->Pause() : Player->Play());
        else if (C.Action == "seek") Player->Seek(C.PosMs);
        else if (C.Action == "next") Player->Next();
        else if (C.Action == "previous") Player->Previous();
        else if (C.Action == "volume") Player->RequestVolume(C.Volume, std::nullopt);
        else if (C.Action == "mute") Player->RequestVolume(St.Volume, C.bFlag);
        else if (C.Action == "shuffle") Player->SetShuffle(C.bFlag);
        else if (C.Action == "repeat") Player->SetRepeat(C.Repeat);
        else if (C.Action == "queue_add") Player->QueueAdd(C.Tracks, false);
        else if (C.Action == "queue_next") Player->QueueAdd(C.Tracks, true);
        else if (C.Action == "queue_remove") bOk = Player->QueueRemove(C.Item);
        else if (C.Action == "queue_move") bOk = Player->QueueMove(C.Item, C.ToIndex);
        else if (C.Action == "queue_jump") bOk = Player->QueueJump(C.Item);
        else bOk = false;
        St.bPresenceDirty = true;
        Result_(bOk, bOk ? std::string_view{} : std::string_view("not_found"));
    };

    const auto SendQueueState = [&](const std::string& To, const std::string& ReqId) {
        if (!Player) {
            return;
        }
        int Index = 0;
        int Total = 0;
        const std::vector<ConnectQueueEntry> Items = Player->GetQueueFromCurrent(100, Index, Total);
        nlohmann::json List = nlohmann::json::array();
        for (const ConnectQueueEntry& E : Items) {
            List.push_back({{"id", E.Id}, {"track", ConnectProtocol::EncodeTrack(E.Track)}});
        }
        nlohmann::json Body = {{"revision", LocalState().QueueRevision}, {"index", Index}, {"total", Total}, {"items", List}};
        if (!ReqId.empty()) {
            Body["req_id"] = ReqId;
        }
        SendBox("queue_state", Body, To);
    };

    // ---------------------------------------------------------------- inbound boxes
    const auto HandleBox = [&](const nlohmann::json& P) {
        const std::string From = P["from"].get<std::string>();
        const bool bToAll = P["to_all"].get<bool>();
        Result<std::string> Plain = ConnectCrypto::Open(St.Keys.BoxKey, ConnectCrypto::BoxAad(St.Keys.GroupId, From, bToAll ? std::string() : St.SelfId), P["box"]);
        if (!Plain) {
            YTM_LOG(LogConnect, Info, "Dropped a box that didn't open");
            return;
        }
        Result<nlohmann::json> Env = ConnectProtocol::ParseE2ePlaintext(*Plain);
        if (!Env) {
            YTM_LOG(LogConnect, Info, "Dropped a malformed box ({})", ErrorCodeToString(Env.error().Code));
            return;
        }
        if (!St.Replay.Accept(From, (*Env)["boot"].get<std::string>(), (*Env)["n"].get<std::uint64_t>(), (*Env)["t"].get<std::int64_t>(), ServerNow())) {
            YTM_LOG(LogConnect, Info, "Dropped a replayed or stale box");
            return;
        }
        const std::string Kind = (*Env)["kind"].get<std::string>();
        const nlohmann::json& B = (*Env)["body"];
        if (Kind == "presence") {
            if (St.Devices.OnPresence(From, ConnectProtocol::DecodePresence(B), SteadyMs())) {
                bDirty = true;
            }
            return;
        }
        // Everything below is addressed: a broadcast of it is a forgery or a bug.
        if (bToAll) {
            return;
        }
        if (Kind == "command") return Execute(From, B);
        if (Kind == "command_result") {
            if (!B["ok"].get<bool>()) {
                const std::string E = B.value("error", std::string());
                Notify(E == "not_active" ? "That device isn't playing anymore." : E == "not_found" ? "That song isn't in the queue anymore." : "The other device couldn't do that.", true);
            }
            return;
        }
        if (Kind == "queue_request") return SendQueueState(From, B["req_id"].get<std::string>());
        if (Kind == "queue_state") {
            St.RemoteQueue.clear();
            for (const nlohmann::json& E : B["items"]) {
                St.RemoteQueue.push_back({.Id = E["id"].get<std::string>(), .Track = ConnectProtocol::DecodeTrack(E["track"])});
            }
            St.RemoteQueueFrom = From;
            bDirty = true;
            return;
        }
        if (Kind == "transfer_request") {
            const std::string Xfer = B["xfer_id"].get<std::string>();
            const std::string To = B["to"].get<std::string>();
            if (!St.bSelfActive || !Player) {
                SendBox("transfer_abort", {{"xfer_id", Xfer}, {"reason", "not_active"}}, From);
                return;
            }
            if (To == St.SelfId) {
                return; // already here
            }
            BeginOffer(Xfer, To);
            return;
        }
        if (Kind == "transfer_offer") return OnTransferOffer(From, B);
        if (Kind == "transfer_ready") return OnTransferReady(From, B);
        if (Kind == "transfer_commit") return OnTransferCommit(From, B);
        if (Kind == "transfer_abort") {
            const std::string Xfer = B["xfer_id"].get<std::string>();
            const std::string Reason = B["reason"].get<std::string>();
            if (Xfer == St.OutXfer || Xfer == St.InXfer) {
                ClearTransfers(true);
            }
            Notify(Reason == "cannot_play" ? "That device can't play." : Reason == "unavailable" ? "That song isn't available on the other device." : "The move didn't happen.", true);
            return;
        }
        if (Kind == "rekey") {
            std::string SecretText = B["group_secret"].get<std::string>();
            Result<std::vector<std::uint8_t>> Secret = Base64UrlDecode(SecretText);
            SecureMemory::Zero(SecretText.data(), SecretText.size());
            if (!Secret || Secret->size() != 32 || !St.Group) {
                return;
            }
            SendBox("rekey_ack", nlohmann::json::object(), From);
            ConnectGroupRecord Next;
            std::copy_n(Secret->begin(), 32, Next.Secret.begin());
            SecureMemory::Zero(Secret->data(), Secret->size());
            Next.ServerUrl = St.Group->ServerUrl;
            YTM_LOG(LogConnect, Info, "Moving to the group's new key (a device was removed)");
            Send("leave", nlohmann::json::object());
            if (AdoptGroup(std::move(Next))) {
                SaveGroup();
                ConnectMember();
            }
            return;
        }
        if (Kind == "rekey_ack") {
            St.RekeyWaiting.erase(From);
            return;
        }
    };

    /** The removal's second half: the rest moved (or the wait is over); retire the old group and move ourselves. */
    const auto FinishRekey = [&] {
        if (!St.RekeyTo) {
            return;
        }
        St.bExpectRetire = true;
        Send("retire", nlohmann::json::object());
        ConnectGroupRecord Next = std::move(*St.RekeyTo);
        St.RekeyTo.reset();
        St.RekeyWaiting.clear();
        if (AdoptGroup(std::move(Next))) {
            SaveGroup();
            ConnectMember();
        }
        St.bExpectRetire = false;
        Notify("Device removed. Your other devices moved to a new key.", false);
    };

    // ---------------------------------------------------------------- inbound frames
    const auto HandleFrame = [&](const std::string& Text) {
        Result<ConnectServerFrame> Parsed = ConnectProtocol::ParseServerFrame(Text);
        if (!Parsed) {
            YTM_LOG(LogConnect, Warning, "Dropped a server frame: {}",
                    Parsed.error().Code == ErrorCode::NotFound ? "unknown type " + Parsed.error().Message : std::string(ErrorCodeToString(Parsed.error().Code)));
            return;
        }
        const std::string& T = Parsed->Type;
        const nlohmann::json& P = Parsed->Payload;
        St.LastReceiveMs = SteadyMs();
        if ((St.Stage == Phase::Handshake || St.Stage == Phase::AwaitProof) && T != "challenge" && T != "server_proof" && T != "error") {
            return;
        }
        if (T == "challenge") {
            if (St.Stage != Phase::Handshake) {
                return;
            }
            St.ChallengeNonce = P["nonce"].get<std::string>();
            St.Clock.AddSample(SteadyMs(), SteadyMs(), P["server_time_ms"].get<double>());
            if (St.Target.Trust.IsPinned()) {
                Result<std::string> Nonce = JamServerAuth::NewNonce();
                if (!Nonce || !Send("server_auth", {{"nonce", *Nonce}})) {
                    ScheduleReconnect();
                    return;
                }
                St.PendingNonce = *Nonce;
                St.Stage = Phase::AwaitProof;
                return;
            }
            SendHello();
            return;
        }
        if (T == "server_proof") {
            if (St.Stage != Phase::AwaitProof || !St.Socket) {
                return;
            }
            Result<JamServerAuthResult> Proven =
                JamServerAuth::Verify(St.Target.Trust, "connect", "", St.PendingNonce, St.Socket->GetTlsCertSha256(), St.Address.bSecure, P);
            St.PendingNonce.clear();
            if (!Proven) {
                YTM_LOG(LogConnect, Warning, "Connect server {} failed verification: {}", St.Target.Label, Proven.error().Message);
                Notify(std::string(JamServerAuth::FailureText), true);
                if (St.SocketMode == Mode::Joiner) {
                    SetPairing(ConnectPairingStage::Failed, std::string(JamServerAuth::FailureText));
                    RestoreAfterJoin();
                } else {
                    ScheduleReconnect();
                }
                return;
            }
            St.Verified = std::move(*Proven);
            SendHello();
            return;
        }
        if (T == "pong") {
            const auto Id = P["ping_id"].get<std::uint32_t>();
            double T0 = P["client_ts"].get<double>();
            if (const auto It = St.PendingPings.find(Id); It != St.PendingPings.end()) {
                T0 = It->second;
                St.PendingPings.erase(It);
            }
            St.Clock.AddSample(T0, SteadyMs(), P["server_time_ms"].get<double>());
            return;
        }
        if (T == "error") {
            const std::string Code = P["code"].get<std::string>();
            if (Code == "rate_limited" && St.SocketMode == Mode::Joiner) {
                St.Pairing.Message = "Too many tries. Wait a minute and try again."; // the close (4001) follows
            } else if (Code == "rate_limited") {
                Notify("Slow down a little.", true);
            } else if (Code == "group_full") {
                Notify("Your group already has the most devices online at once.", true);
            } else if (Code == "not_found" && St.SocketMode == Mode::Member && St.Pairing.Stage != ConnectPairingStage::None) {
                // a pairing step that's gone (expired): pair_ended follows
            }
            return;
        }
        // --- Joiner socket ---
        if (St.SocketMode == Mode::Joiner) {
            if (T == "pair_waiting") {
                St.Stage = Phase::Pairing;
                St.Pairing.Stage = ConnectPairingStage::Joining;
                bDirty = true;
                return;
            }
            if (T == "pair_key" && St.Joiner) {
                Result<ConnectJoinerPairing::Reveal> R =
                    St.Joiner->OnKey(P["pair_id"].get<std::string>(), P["public_key"].get<std::string>(), ConnectPeerInfo{.Name = St.DeviceName, .Type = St.DeviceType});
                if (!R) {
                    Send("pair_cancel", nlohmann::json::object());
                    SetPairing(ConnectPairingStage::Failed, "Pairing failed (the other side didn't check out).");
                    RestoreAfterJoin();
                    return;
                }
                Send("pair_reveal", {{"public_key", R->PublicKey}, {"nonce", R->Nonce}, {"info", R->Info}});
                St.Pairing.Sas = std::format("{} {}", St.Joiner->GetSas().substr(0, 3), St.Joiner->GetSas().substr(3));
                St.Pairing.Stage = ConnectPairingStage::JoinerConfirm;
                bDirty = true;
                return;
            }
            if (T == "pair_granted" && St.Joiner) {
                Result<ConnectJoinerPairing::Grant> G = St.Joiner->OnGranted(P["grant"]);
                if (!G) {
                    SetPairing(ConnectPairingStage::Failed, "Pairing failed (the grant didn't check out).");
                    RestoreAfterJoin();
                    return;
                }
                ConnectGroupRecord Record;
                Record.Secret = G->Secret;
                SecureMemory::Zero(G->Secret.data(), G->Secret.size());
                Record.ServerUrl = St.Target.Url;
                const std::string Inviter = G->InviterName;
                St.Joiner.reset();
                St.JoinCode.clear();
                CloseSocket(1000);
                if (AdoptGroup(std::move(Record))) {
                    SaveGroup();
                    St.Pairing.PeerName = Inviter;
                    SetPairing(ConnectPairingStage::Done, std::format("Paired with {}.", Inviter));
                    ConnectMember();
                } else {
                    SetPairing(ConnectPairingStage::Failed, "Pairing failed.");
                    St.Stage = Phase::Idle;
                }
                return;
            }
            if (T == "pair_ended") {
                SetPairing(ConnectPairingStage::Failed, PairEndedText(P["reason"].get<std::string>(), false));
                RestoreAfterJoin();
                return;
            }
            return;
        }
        // --- Member socket ---
        if (T == "welcome") {
            if (St.Stage != Phase::AwaitWelcome) {
                return;
            }
            St.Stage = Phase::Live;
            St.SelfId = P["device_id"].get<std::string>();
            St.Devices.Clear();
            for (const nlohmann::json& Id : P["devices"]) {
                St.Devices.OnOnline(Id.get<std::string>(), SteadyMs());
            }
            St.bEverConnected = true;
            St.ReconnectAttempt = 0;
            St.PingBurstLeft = 8;
            St.NextPingMs = SteadyMs();
            St.NextRefreshMs = SteadyMs() + 30'000.0;
            St.bPresenceDirty = true;
            YTM_LOG(LogConnect, Info, "In the Connect group ({} other device(s) online)", P["devices"].size());
            if (St.bPairAfterWelcome) {
                St.bPairAfterWelcome = false;
                Send("pair_start", nlohmann::json::object());
            }
            bDirty = true;
            return;
        }
        if (T == "device_online") {
            St.Devices.OnOnline(P["device_id"].get<std::string>(), SteadyMs());
            St.bPresenceDirty = true; // so it learns about us at once
            bDirty = true;
            return;
        }
        if (T == "device_offline") {
            const std::string Id = P["device_id"].get<std::string>();
            St.Devices.OnOffline(Id);
            // Not Forget(Id): the server sends device_offline, and the server is who the replay
            // guard is for. Only senders silent past the clock window are dropped (ADR-0230).
            St.Replay.Prune(ServerNow());
            if (Id == St.OutTo || Id == St.InFrom) {
                ClearTransfers(true);
            }
            St.RekeyWaiting.erase(Id);
            bDirty = true;
            return;
        }
        if (T == "relay") {
            HandleBox(P);
            return;
        }
        if (T == "ack") {
            if (!St.PendingRemoval.empty()) {
                // remove_device went through: move everyone else to a new secret.
                const std::string Removed = St.PendingRemoval;
                St.PendingRemoval.clear();
                Result<std::array<std::uint8_t, 32>> Secret = ConnectCrypto::NewGroupSecret();
                if (!Secret || !St.Group) {
                    return;
                }
                ConnectGroupRecord Next;
                Next.Secret = *Secret;
                SecureMemory::Zero(Secret->data(), Secret->size());
                Next.ServerUrl = St.Group->ServerUrl;
                const std::string SecretText = Base64UrlEncode(Next.Secret);
                St.RekeyWaiting.clear();
                for (const auto& [Id, D] : St.Devices.GetAll()) {
                    if (Id != Removed && SendBox("rekey", {{"group_secret", SecretText}}, Id)) {
                        St.RekeyWaiting.insert(Id);
                    }
                }
                St.RekeyTo = std::move(Next);
                St.RekeyDeadlineMs = SteadyMs() + 3000.0;
                if (St.RekeyWaiting.empty()) {
                    FinishRekey();
                }
            }
            return;
        }
        if (T == "pair_code") {
            St.Inviter = std::make_unique<ConnectInviterPairing>(P["pair_id"].get<std::string>());
            const std::string Code = P["code"].get<std::string>();
            St.Pairing = ConnectPairingState{};
            St.Pairing.bInviter = true;
            St.Pairing.Stage = ConnectPairingStage::CodeShown;
            St.Pairing.Code = ConnectCrypto::FormatCode(Code);
            St.Pairing.QrText = St.Address.HttpUrl("/connect/") + "#pair=" + Code;
            St.Pairing.ExpiresAtWallMs = WallMs() + (P["expires_at_ms"].get<std::int64_t>() - ServerNow());
            bDirty = true;
            return;
        }
        if (T == "pair_request") {
            if (!St.Inviter || St.Inviter->GetPairId() != P["pair_id"].get<std::string>()) {
                return;
            }
            Result<std::string> Key = St.Inviter->OnRequest(P["commitment"].get<std::string>());
            if (!Key) {
                Send("pair_cancel", {{"pair_id", St.Inviter->GetPairId()}});
                SetPairing(ConnectPairingStage::Failed, "Pairing failed.");
                return;
            }
            Send("pair_key", {{"pair_id", St.Inviter->GetPairId()}, {"public_key", *Key}});
            St.Pairing.Stage = ConnectPairingStage::Requested;
            St.Pairing.Code.clear(); // burned on the server: no longer worth showing
            St.Pairing.QrText.clear();
            bDirty = true;
            return;
        }
        if (T == "pair_reveal") {
            if (!St.Inviter || St.Inviter->GetPairId() != P["pair_id"].get<std::string>()) {
                return;
            }
            Result<ConnectPeerInfo> Peer = St.Inviter->OnReveal(P["public_key"].get<std::string>(), P["nonce"].get<std::string>(), P["info"]);
            if (!Peer) {
                YTM_LOG(LogConnect, Warning, "Pairing refused: {}", Peer.error().Message);
                Send("pair_cancel", {{"pair_id", St.Inviter->GetPairId()}});
                SetPairing(ConnectPairingStage::Failed, "The new device didn't check out, so it wasn't let in. Try again with a new code.");
                return;
            }
            St.Pairing.PeerName = Peer->Name;
            St.Pairing.PeerType = Peer->Type;
            St.Pairing.Sas = std::format("{} {}", St.Inviter->GetSas().substr(0, 3), St.Inviter->GetSas().substr(3));
            St.Pairing.Stage = ConnectPairingStage::Confirm;
            bDirty = true;
            return;
        }
        if (T == "pair_ended") {
            const std::string Reason = P["reason"].get<std::string>();
            if (Reason == "completed") {
                SetPairing(ConnectPairingStage::Done, std::format("{} was added.", St.Pairing.PeerName.empty() ? std::string("The device") : St.Pairing.PeerName));
            } else if (St.Pairing.Stage != ConnectPairingStage::Failed && St.Pairing.Stage != ConnectPairingStage::None) {
                SetPairing(ConnectPairingStage::Failed, PairEndedText(Reason, true));
            }
            return;
        }
    };

    const auto HandleClose = [&](const std::uint16_t Code) {
        YTM_LOG(LogConnect, Info, "Connect socket closed ({})", Code);
        if (St.SocketMode == Mode::Joiner) {
            if (St.Pairing.Stage == ConnectPairingStage::Done || !St.Joiner) {
                return;
            }
            if (Code == 4004 && TryNextJoinServer()) {
                return; // the code lives on another server
            }
            SetPairing(ConnectPairingStage::Failed, Code == 4004   ? "That code is wrong or has expired. Ask for a new one."
                                                    : Code == 4001 ? St.Pairing.Message.empty() ? "The server refused the pairing." : St.Pairing.Message
                                                                   : "Pairing didn't finish. Try again.");
            RestoreAfterJoin();
            return;
        }
        if (St.Stage == Phase::AwaitProof && Code >= 4000) {
            Notify(std::string(JamServerAuth::FailureText), true);
            ScheduleReconnect();
            return;
        }
        switch (Code) {
            case 4003:
                ForgetGroup("This device was removed from your group. Pair it again to use Connect.");
                return;
            case 4006:
                if (St.bExpectRetire) {
                    return;
                }
                ForgetGroup("Your devices' group was replaced. Pair this device again.");
                return;
            case 4005:
                // Another process with this install's key took the seat (a second window): stay out.
                Notify("Connect moved to another Unrecorded window on this PC.", false);
                CloseSocket(1000);
                St.Stage = Phase::Idle;
                bDirty = true;
                return;
            default: break;
        }
        ScheduleReconnect();
    };

    // ---------------------------------------------------------------- commands (hooks)
    H.Start = [&](JamServerPlan Plan) {
        St.Plan = std::move(Plan);
        if (St.Group || Options.GroupFile.empty()) {
            if (St.Group && St.Stage == Phase::Idle) {
                ConnectMember();
            }
            return;
        }
        Result<std::optional<ConnectGroupRecord>> Loaded = ConnectGroupStore::Load(Options.GroupFile);
        if (!Loaded) {
            YTM_LOG(LogConnect, Warning, "Connect group file unreadable ({}); Connect stays off", Loaded.error().Message);
            return;
        }
        if (*Loaded && AdoptGroup(std::move(**Loaded))) {
            ConnectMember();
        }
    };
    H.SetDeviceInfo = [&](std::string Name, const ConnectDeviceType Type) {
        St.DeviceName = Name.empty() ? std::string("Unrecorded") : Name.substr(0, 64);
        St.DeviceType = Type;
        St.bPresenceDirty = true;
        bDirty = true;
    };
    H.SetLocalVolume = [&](const int Volume, const bool bMuted) {
        if (Volume != St.Volume || bMuted != St.bMuted) {
            St.Volume = std::clamp(Volume, 0, 100);
            St.bMuted = bMuted;
            St.bPresenceDirty = true;
        }
    };
    H.AddDevice = [&] {
        St.Pairing = ConnectPairingState{};
        St.Pairing.bInviter = true;
        St.Pairing.Stage = ConnectPairingStage::Starting;
        bDirty = true;
        if (St.Stage == Phase::Live) {
            Send("pair_start", nlohmann::json::object());
            return;
        }
        St.bPairAfterWelcome = true;
        if (St.Group) {
            if (St.Stage == Phase::Idle) {
                ConnectMember();
            }
            return;
        }
        // No group yet: this device makes one, on the first configured server.
        if (St.Plan.Servers.empty()) {
            SetPairing(ConnectPairingStage::Failed, "Set a Jam server in Settings first.");
            return;
        }
        std::string Url = St.Plan.Servers.front().Url;
        if (St.Plan.bByLatency && St.Plan.Servers.size() > 1) {
            std::optional<double> Best;
            for (const JamServerTarget& T : St.Plan.Servers) {
                const std::optional<double> Rtt = JamServers::MeasureRtt(*Options.Transport, T.Url, std::chrono::milliseconds{3000});
                if (Rtt && (!Best || *Rtt < *Best)) {
                    Best = Rtt;
                    Url = T.Url;
                }
            }
        }
        Result<std::array<std::uint8_t, 32>> Secret = ConnectCrypto::NewGroupSecret();
        if (!Secret) {
            SetPairing(ConnectPairingStage::Failed, "Couldn't make a group (no randomness).");
            return;
        }
        ConnectGroupRecord Record;
        Record.Secret = *Secret;
        SecureMemory::Zero(Secret->data(), Secret->size());
        Record.ServerUrl = Url;
        if (!AdoptGroup(std::move(Record))) {
            SetPairing(ConnectPairingStage::Failed, "That server address isn't usable for Connect.");
            return;
        }
        SaveGroup();
        YTM_LOG(LogConnect, Info, "Made a Connect group on {}", St.Target.Label);
        ConnectMember();
    };
    H.CancelPairing = [&] {
        if (St.Joiner) {
            Send("pair_cancel", nlohmann::json::object());
            SetPairing(ConnectPairingStage::None, {});
            RestoreAfterJoin();
            return;
        }
        if (St.Inviter && St.Stage == Phase::Live) {
            Send("pair_cancel", {{"pair_id", St.Inviter->GetPairId()}});
        }
        St.bPairAfterWelcome = false;
        SetPairing(ConnectPairingStage::None, {});
    };
    H.ApprovePairing = [&] {
        if (!St.Inviter || St.Pairing.Stage != ConnectPairingStage::Confirm || !St.Group) {
            return;
        }
        Result<nlohmann::json> Grant = St.Inviter->Grant(St.Group->Secret, St.DeviceName);
        if (!Grant || !Send("pair_grant", {{"pair_id", St.Inviter->GetPairId()}, {"grant", *Grant}})) {
            SetPairing(ConnectPairingStage::Failed, "Pairing failed.");
            return;
        }
        YTM_LOG(LogConnect, Info, "Pairing approved");
    };
    H.DeclinePairing = [&] {
        if (St.Inviter && St.Stage == Phase::Live) {
            Send("pair_cancel", {{"pair_id", St.Inviter->GetPairId()}});
        }
        SetPairing(ConnectPairingStage::Failed, "Declined. The other device wasn't let in.");
    };
    H.DismissPairing = [&] {
        if (St.Pairing.Stage == ConnectPairingStage::Done || St.Pairing.Stage == ConnectPairingStage::Failed) {
            SetPairing(ConnectPairingStage::None, {});
        }
    };
    H.JoinWithCode = [&](const std::string& Typed) {
        const std::optional<std::string> Code = ConnectCrypto::NormaliseCode(Typed);
        St.Pairing = ConnectPairingState{};
        if (!Code) {
            SetPairing(ConnectPairingStage::Failed, "A code is 8 letters and digits, like ABCD-1234.");
            return;
        }
        if (St.Plan.Servers.empty()) {
            SetPairing(ConnectPairingStage::Failed, "Set a Jam server in Settings first.");
            return;
        }
        if (St.Stage == Phase::Live) {
            Send("leave", nlohmann::json::object());
        }
        CloseSocket(1000);
        St.JoinCode = *Code;
        St.JoinCandidates = St.Plan.Servers;
        St.JoinIndex = 0;
        St.Pairing.Stage = ConnectPairingStage::Joining;
        bDirty = true;
        if (!TryNextJoinServer()) {
            SetPairing(ConnectPairingStage::Failed, "Couldn't reach the server.");
            RestoreAfterJoin();
        }
    };
    H.RemoveDevice = [&](const std::string& Id) {
        if (St.Stage != Phase::Live || Id == St.SelfId) {
            return;
        }
        St.PendingRemoval = Id;
        Send("remove_device", {{"device_id", Id}});
    };
    H.LeaveGroup = [&] { ForgetGroup({}); };
    H.TransferTo = [&](const std::string& To) {
        if (St.Stage != Phase::Live) {
            Notify("Not connected to your devices right now.", true);
            return;
        }
        const std::string Xfer = ShortId(St.Random);
        const ConnectAuthority A = St.Devices.Resolve(St.SelfId, St.bSelfActive, St.SelfEpoch);
        if (St.bSelfActive) {
            if (To != St.SelfId) {
                BeginOffer(Xfer, To);
            }
            return;
        }
        if (A.DeviceId.empty()) {
            Notify("Nothing is playing on your devices.", true);
            return;
        }
        SendBox("transfer_request", {{"xfer_id", Xfer}, {"to", To}}, A.DeviceId);
    };
    H.SendCommand = [&](const std::string& To, ConnectCommand C) {
        if (St.Stage != Phase::Live || To.empty() || To == St.SelfId) {
            return;
        }
        SendBox("command", ConnectProtocol::EncodeCommand(ShortId(St.Random), C), To);
    };
    H.RequestQueue = [&](const std::string& To) {
        if (St.Stage == Phase::Live && !To.empty() && To != St.SelfId) {
            SendBox("queue_request", {{"req_id", ShortId(St.Random)}}, To);
        }
    };
    H.Drop = [&] {
        if (St.Socket) {
            ScheduleReconnect();
            St.ReconnectAtMs = SteadyMs() + 200.0;
        }
    };

    // ---------------------------------------------------------------- publish
    const auto Publish = [&] {
        ConnectSnapshot Snap;
        switch (St.Stage) {
            case Phase::Idle: Snap.Connection = St.Group ? ConnectConnectionState::Reconnecting : ConnectConnectionState::Off; break;
            case Phase::Handshake:
            case Phase::AwaitProof:
            case Phase::AwaitWelcome:
            case Phase::Pairing: Snap.Connection = St.bEverConnected ? ConnectConnectionState::Reconnecting : ConnectConnectionState::Connecting; break;
            case Phase::Live: Snap.Connection = ConnectConnectionState::Connected; break;
            case Phase::Backoff: Snap.Connection = ConnectConnectionState::Reconnecting; break;
        }
        if (St.Stage == Phase::Idle && St.Group && St.SocketMode == Mode::Member) {
            Snap.Connection = ConnectConnectionState::Reconnecting;
        }
        Snap.bHasGroup = St.Group.has_value();
        if (St.Group) {
            Snap.ServerUrl = St.Group->ServerUrl;
            Snap.ServerLabel = St.Target.Label;
            Snap.RemoteUrl = St.Address.HttpUrl("/connect/");
            Snap.ServerTrust = !St.Target.Trust.IsPinned() ? JamServerTrustState::Unverified : St.Verified ? JamServerTrustState::Verified : JamServerTrustState::Verifying;
        }
        Snap.SelfId = St.SelfId;
        Snap.SelfName = St.DeviceName;
        const ConnectAuthority A = St.Devices.Resolve(St.SelfId, St.bSelfActive, St.SelfEpoch);
        Snap.ActiveDeviceId = A.DeviceId;
        Snap.bSelfActive = St.bSelfActive;
        const std::int64_t Now = ServerNow();
        if (St.Stage == Phase::Live) {
            const ConnectLocalState L = LocalState();
            ConnectDeviceView Self;
            Self.Id = St.SelfId;
            Self.bSelf = true;
            Self.bHasPresence = true;
            Self.Name = St.DeviceName;
            Self.Type = St.DeviceType;
            Self.bCanPlay = Player != nullptr;
            Self.bActive = !A.DeviceId.empty() && A.DeviceId == St.SelfId;
            Self.State = L.State;
            Self.Now = L.Now;
            Self.PositionMs = L.PositionMs;
            Self.DurationMs = L.DurationMs;
            Self.Volume = St.Volume;
            Self.bMuted = St.bMuted;
            Self.bShuffle = L.bShuffle;
            Self.Repeat = L.Repeat;
            Snap.Devices.push_back(std::move(Self));
            for (const auto& [Id, D] : St.Devices.GetAll()) {
                ConnectDeviceView V;
                V.Id = Id;
                if (D.Presence) {
                    const ConnectPresence& P = *D.Presence;
                    V.bHasPresence = true;
                    V.Name = P.Name;
                    V.Type = P.Type;
                    V.bCanPlay = P.bCanPlay;
                    V.State = P.State;
                    V.Now = P.Now;
                    V.PositionMs = P.PosMs + (P.State == ConnectPlayState::Playing ? std::max<std::int64_t>(0, Now - P.AtServerMs) : 0);
                    if (P.DurationMs > 0) {
                        V.PositionMs = std::min(V.PositionMs, P.DurationMs);
                    }
                    V.DurationMs = P.DurationMs;
                    V.Volume = P.Volume;
                    V.bMuted = P.bMuted;
                    V.bShuffle = P.bShuffle;
                    V.Repeat = P.Repeat;
                }
                V.bActive = Id == A.DeviceId;
                Snap.Devices.push_back(std::move(V));
            }
        }
        Snap.Pairing = St.Pairing;
        Snap.Transfer = !St.OutXfer.empty() ? "sending" : !St.InXfer.empty() ? "receiving" : "";
        Snap.TransferPeerId = !St.OutXfer.empty() ? St.OutTo : St.InFrom;
        Snap.RemoteQueue = St.RemoteQueue;
        Snap.RemoteQueueFrom = St.RemoteQueueFrom;
        Snap.SnapshotWallMs = WallMs();
        {
            std::scoped_lock Lock(SnapshotMutex);
            Snapshot = Snap;
        }
        if (Options.Events.OnStateChanged) {
            Options.Events.OnStateChanged(Snap);
        }
    };

    St.Boot = ConnectCrypto::NewBootId().value_or(std::string("AAAAAAAAAAA"));
    Publish();

    // ---------------------------------------------------------------- the loop
    double NextPollMs = 0.0;
    while (!Token.stop_requested()) {
        std::deque<std::function<void()>> Work;
        std::deque<std::unique_ptr<Inbound>> Frames;
        {
            std::unique_lock Lock(QueueMutex);
            double Deadline = SteadyMs() + 100.0;
            if (St.FadeStartLocalMs > 0.0) {
                Deadline = std::min(Deadline, std::max(SteadyMs() + 10.0, std::min(St.FadeStartLocalMs, SteadyMs() + 20.0)));
            }
            if (St.InStartLocalMs > 0.0) {
                Deadline = std::min(Deadline, St.InStartLocalMs);
            }
            if (St.Stage == Phase::Backoff) {
                Deadline = std::min(Deadline, St.ReconnectAtMs);
            }
            if (St.Stage == Phase::Live && St.PingBurstLeft > 0) {
                Deadline = std::min(Deadline, St.NextPingMs);
            }
            const auto Wait = std::chrono::duration<double, std::milli>(std::max(0.0, Deadline - SteadyMs()));
            QueueCv.wait_for(Lock, Token, std::chrono::duration_cast<std::chrono::microseconds>(Wait), [&] { return !Queue.empty() || !Inbox.empty(); });
            Work.swap(Queue);
            Frames.swap(Inbox);
        }
        for (std::unique_ptr<Inbound>& In : Frames) {
            if (In->Generation != St.Generation) {
                continue;
            }
            if (In->Message.bClosed) {
                HandleClose(In->Message.CloseCode);
            } else {
                HandleFrame(In->Message.Text);
            }
        }
        for (std::function<void()>& W : Work) {
            W();
        }

        const double Now = SteadyMs();
        // --- the target's start and the sender's fade: exact wake-ups ---
        if (St.InStartLocalMs > 0.0 && Now >= St.InStartLocalMs && Player) {
            const ConnectHandoff::StartPlan Plan = ConnectHandoff::PlanStart(St.InStartAtServerMs, St.InPosMs, St.bInPlaying, ServerNow());
            if (Plan.PosMs != St.InPosMs) {
                Player->Seek(Plan.PosMs); // the commit came late: skip ahead by the lateness
            }
            if (St.bInPlaying) {
                Player->Play();
            }
            YTM_LOG(LogConnect, Info, "Transfer {} landed here", St.InXfer);
            Notify("Playing on this device.", false);
            St.InXfer.clear();
            St.InFrom.clear();
            St.InStartLocalMs = 0.0;
            St.bPresenceDirty = true;
            bDirty = true;
        }
        if (St.FadeStartLocalMs > 0.0 && Now >= St.FadeStartLocalMs && Player) {
            const float Gain = ConnectHandoff::FadeGain(Now - St.FadeStartLocalMs, St.FadeLengthMs);
            if (Gain <= 0.0f) {
                Player->StopAfterHandoff();
                St.ClaimHoldUntilMs = Now + 1500.0;
                St.FadeStartLocalMs = 0.0;
                St.bPresenceDirty = true;
                bDirty = true;
            } else {
                Player->SetFadeGain(Gain);
            }
        }

        // --- connection upkeep ---
        if ((St.Stage == Phase::Handshake || St.Stage == Phase::AwaitProof || St.Stage == Phase::AwaitWelcome) && Now > St.HandshakeDeadlineMs) {
            if (St.SocketMode == Mode::Joiner) {
                SetPairing(ConnectPairingStage::Failed, "The server didn't answer.");
                RestoreAfterJoin();
            } else {
                ScheduleReconnect();
            }
        }
        if (St.Stage == Phase::Backoff && Now >= St.ReconnectAtMs) {
            if (!OpenSocket(Mode::Member)) {
                ScheduleReconnect();
            }
        }
        if (St.Stage == Phase::Live || St.Stage == Phase::Pairing) {
            if (Now - St.LastReceiveMs > static_cast<double>(Options.DeadAfter.count())) {
                YTM_LOG(LogConnect, Info, "Connect socket silent: reconnecting");
                if (St.SocketMode == Mode::Joiner) {
                    SetPairing(ConnectPairingStage::Failed, "Lost the connection while pairing.");
                    RestoreAfterJoin();
                } else {
                    ScheduleReconnect();
                }
            } else if (St.Stage == Phase::Live) {
                if (St.PingBurstLeft > 0 && Now >= St.NextPingMs) {
                    SendPing();
                    --St.PingBurstLeft;
                    St.NextPingMs = Now + 100.0;
                }
                if (Now >= St.NextRefreshMs) {
                    St.PingBurstLeft = 4;
                    St.NextPingMs = Now;
                    St.NextRefreshMs = Now + 30'000.0;
                }
                if (St.PingBurstLeft == 0 && Now - St.LastReceiveMs > 4000.0 && Now - St.LastKeepAliveMs > 2000.0) {
                    St.LastKeepAliveMs = Now;
                    SendPing();
                }
            } else if (Now - St.LastKeepAliveMs > 4000.0) {
                St.LastKeepAliveMs = Now;
                SendPing();
            }
        }

        // --- group upkeep (10 Hz) ---
        if (St.Stage == Phase::Live && Now >= NextPollMs) {
            NextPollMs = Now + 100.0;
            if (!St.Devices.Expire(Now).empty()) {
                bDirty = true;
            }
            const ConnectLocalState L = LocalState();
            // Local playback started on its own (the user pressed play here): claim the authority.
            const bool bHandoffHere = !St.InXfer.empty() || St.FadeStartLocalMs > 0.0;
            if (L.State == ConnectPlayState::Playing && !St.bSelfActive && !bHandoffHere && Now >= St.ClaimHoldUntilMs) {
                Claim(0);
                YTM_LOG(LogConnect, Info, "Playing here: this device is now the one that plays");
            }
            // A higher claim elsewhere: stop here.
            const ConnectAuthority A = St.Devices.Resolve(St.SelfId, St.bSelfActive, St.SelfEpoch);
            if (St.bSelfActive && A.DeviceId != St.SelfId) {
                St.bSelfActive = false;
                if (Player && (L.State == ConnectPlayState::Playing || L.State == ConnectPlayState::Loading)) {
                    Player->Pause();
                }
                St.ClaimHoldUntilMs = Now + 1500.0;
                St.bPresenceDirty = true;
                bDirty = true;
            }
            const bool bRemote = !A.DeviceId.empty() && A.DeviceId != St.SelfId;
            if (bRemote != St.bLastRemoteAuthority || A.DeviceId != St.LastAuthority) {
                if (bRemote != St.bLastRemoteAuthority && Player) {
                    Player->OnRemoteAuthority(bRemote);
                }
                St.bLastRemoteAuthority = bRemote;
                St.LastAuthority = A.DeviceId;
                bDirty = true;
            }
            // Target: the track is loaded (paused): say we're ready.
            if (!St.InXfer.empty() && !St.bInReadySent) {
                if (L.State == ConnectPlayState::Paused && L.Now && L.Now->VideoId == St.InVideoId) {
                    St.bInReadySent = true;
                    St.InDeadlineMs = Now + ConnectHandoff::CommitTimeoutMs;
                    SendBox("transfer_ready", {{"xfer_id", St.InXfer}, {"lead_ms", std::clamp<std::int64_t>(Options.TargetLeadMs, 0, 10000)}}, St.InFrom);
                } else if (Now > St.InDeadlineMs) {
                    SendBox("transfer_abort", {{"xfer_id", St.InXfer}, {"reason", "unavailable"}}, St.InFrom);
                    Notify("That song couldn't load on this device.", true);
                    ClearTransfers(true);
                }
            } else if (!St.InXfer.empty() && St.InStartLocalMs == 0.0 && Now > St.InDeadlineMs) {
                ClearTransfers(true);
            }
            if (!St.OutXfer.empty() && Now > St.OutDeadlineMs) {
                SendBox("transfer_abort", {{"xfer_id", St.OutXfer}, {"reason", "timeout"}}, St.OutTo);
                Notify("The other device didn't answer.", true);
                ClearTransfers(true);
            }
            if (St.RekeyTo && (St.RekeyWaiting.empty() || Now > St.RekeyDeadlineMs)) {
                FinishRekey();
            }
            // Presence: on change (at most 4 per second) and every PresenceEvery.
            if (St.Stage == Phase::Live) {
                const ConnectPresence& Last = St.LastPresence;
                const std::int64_t Expected = Last.PosMs + (Last.State == ConnectPlayState::Playing ? ServerNow() - Last.AtServerMs : 0);
                const bool bChanged = L.State != Last.State || (L.Now.has_value() != Last.Now.has_value()) || (L.Now && Last.Now && L.Now->VideoId != Last.Now->VideoId)
                                      || L.bShuffle != Last.bShuffle || L.Repeat != Last.Repeat || L.QueueRevision != St.LastQueueRevision
                                      || std::llabs(L.PositionMs - Expected) > 1500 || St.bSelfActive != Last.bActive;
                if (bChanged) {
                    St.bPresenceDirty = true;
                    St.LastQueueRevision = L.QueueRevision;
                    bDirty = true;
                }
                if ((St.bPresenceDirty && Now - St.LastPresenceSentMs >= 250.0) || Now >= St.NextPresenceMs) {
                    SendPresence();
                    bDirty = true;
                }
            }
        }
        if (bDirty) {
            bDirty = false;
            Publish();
        }
    }

    // Shutdown: say goodbye.
    if (St.Stage == Phase::Live) {
        Send("leave", nlohmann::json::object());
    }
    CloseSocket(1000);
    St.Keys.Wipe();
    if (St.Group) {
        St.Group->Wipe();
    }
    St.HooksPtr = nullptr;
}

} // namespace unsignedhx
