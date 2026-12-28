#include "engine/Public/Jam/JamClient.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <optional>
#include <random>
#include <utility>
#include <vector>

#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Jam/ClockSync.h"
#include "engine/Public/Jam/JamIdentity.h"
#include "engine/Public/Jam/JamLink.h"
#include "engine/Public/Jam/JamProtocol.h"
#include "engine/Public/Jam/JamRoom.h"
#include "engine/Public/Jam/JamServerAuth.h"
#include "engine/Public/Jam/JamServers.h"
#include "engine/Public/Jam/JamTransport.h"
#include "engine/Public/Jam/SeqTracker.h"

namespace unsignedhx {

namespace {
    double SteadyMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

    std::int64_t WallMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    /** A token bucket mirroring a server limit, so the UI can say "slow down" before the server does. */
    struct Bucket {
        double Burst = 1.0;
        double PerSec = 1.0;
        double Tokens = 1.0;
        double LastMs = 0.0;

        /** Takes one token; returns 0 or the ms until one is available. */
        std::int64_t Take(const double NowMs) {
            Tokens = std::min(Burst, Tokens + (NowMs - LastMs) / 1000.0 * PerSec);
            LastMs = NowMs;
            if (Tokens >= 1.0) {
                Tokens -= 1.0;
                return 0;
            }
            return PerSec > 0 ? static_cast<std::int64_t>(std::ceil((1.0 - Tokens) / PerSec * 1000.0)) : 1000;
        }
    };

    /** Where the Jam thread is with the current connection. */
    enum class Phase : std::uint8_t {
        Idle,
        /** Waiting for challenge. */
        Handshake,
        /** server_auth sent to a pinned server, waiting for server_proof (ADR-0190). */
        AwaitProof,
        /** hello sent, waiting for welcome. */
        AwaitWelcome,
        /** welcome received. */
        Live,
        /** Socket lost; reconnect at ReconnectAtMs. */
        Backoff,
        /** Over. */
        Ended,
    };

    std::string CloseReasonText(const std::uint16_t Code) {
        switch (Code) {
            case 4003: return "The host removed you from this Jam.";
            case 4004: return "This Jam has ended, or the link is no longer valid.";
            case 4005: return "This Jam was opened in another Unrecorded window on this PC.";
            case 4001: return "The Jam server refused to let you in (the room may be full).";
            default: return "The connection to the Jam was lost.";
        }
    }

    std::string ErrorText(const std::string& Code) {
        if (Code == "forbidden") return "Only the host can do that.";
        if (Code == "queue_full") return "The Jam queue is full (200 tracks).";
        if (Code == "rate_limited") return "Slow down a little.";
        if (Code == "not_found") return "That item is no longer there.";
        if (Code == "conflict") return "Nothing to play yet: add a track first.";
        if (Code == "bad_request") return "The Jam server didn't accept that.";
        return "The Jam server refused that request.";
    }
} // namespace

/** One frame (or the close) from a reader thread. */
struct JamClient::Inbound {
    /** Connection generation it belongs to (stale readers are ignored). */
    std::uint64_t Generation = 0;
    /** The message, or a close. */
    JamWsMessage Message;
};

/** Jam-thread state. */
struct JamClient::State {
    // --- Session ---
    JamServerAddress Address;
    std::string ServerUrl;
    /** The server and what it must prove (ADR-0190). */
    JamServerTarget Target;
    /** The last proof that checked out (REST pre-flight or this room's socket). */
    std::optional<JamServerAuthResult> Verified;
    /** The nonce of the server_auth in flight on this socket. */
    std::string PendingNonce;
    /** The server's challenge nonce on this socket (what hello signs). */
    std::string ChallengeNonce;
    std::string SessionId;
    std::string JoinToken;
    std::string WsPath;
    /** Presented in the first hello only (claims the seat); wiped after. */
    std::string HostTokenToClaim;
    /** From host_granted (REST authority); never leaves this struct. */
    std::string HostToken;
    /** From welcome (REST authority); never leaves this struct. */
    std::string ParticipantToken;
    JamProfile Profile;

    // --- Connection ---
    Phase Stage = Phase::Idle;
    std::unique_ptr<IJamWebSocket> Socket;
    std::jthread Reader;
    std::uint64_t Generation = 0;
    std::uint64_t ClientSeq = 0;
    double HandshakeDeadlineMs = 0.0;
    double LastReceiveMs = 0.0;
    double LastSendMs = 0.0;
    /** Last keep-alive ping. */
    double LastKeepAliveMs = 0.0;
    double DisconnectedAtMs = 0.0;
    bool bEverConnected = false;
    int ReconnectAttempt = 0;
    double ReconnectAtMs = 0.0;
    /** Test hook: no reconnect before this. */
    double HoldReconnectUntilMs = 0.0;
    std::mt19937 Random{std::random_device{}()};

    // --- Protocol state ---
    SeqTracker Seq;
    ClockSync Clock;
    std::uint32_t NextPingId = 1;
    std::map<std::uint32_t, double> PendingPings;
    int PingBurstLeft = 0;
    double NextPingMs = 0.0;
    double NextRefreshMs = 0.0;
    double NextPulseMs = 0.0;
    bool bResyncRequested = false;
    /** A retry-safe command waiting for its answer, or for its re-send (ADR-0239). */
    struct SentCommand {
        std::string Type;
        nlohmann::json Payload;
        /** Re-sends so far. */
        int Attempt = 0;
    };
    /** Retry-safe commands sent on this socket and not yet answered, by client seq (at most 32). */
    std::map<std::uint64_t, SentCommand> Unanswered;
    /** Commands to re-send after an `internal` error, with the local time they are due. */
    std::vector<std::pair<double, SentCommand>> Resends;
    /**
     * Whether queue_add and chat carry a cmd_id on this socket. A server from before ADR-0239
     * refuses the unknown field with bad_request; the client then sends them without it.
     */
    bool bServerTakesCmdId = true;
    /** Client seq of the resync in flight (0 = none), so an error answering it can ask again. */
    std::uint64_t ResyncSeq = 0;
    /** Local time to ask for the snapshot again after a failed resync (0 = not scheduled). */
    double ResyncAtMs = 0.0;
    /** Failed resyncs in a row; past MaxResyncFailures the client reconnects instead. */
    int ResyncFailures = 0;

    // --- Room ---
    JamRoomState Room;
    bool bHasRoom = false;
    std::string SelfId;
    bool bIsHost = false;
    JamLimits Limits;
    std::optional<JamPlayheadSample> Playhead;
    std::string EndReason;
    Bucket ChatBucket{5, 1, 5, 0};
    Bucket ReactionBucket{10, 3, 10, 0};

    // --- Sync ---
    JamFollower Follower;
    std::optional<double> WakeAtMs;

    explicit State(const DriftConfig& Config) : Follower(Config) {}
};

JamClient::JamClient(JamClientOptions InOptions) : Options(std::move(InOptions)), S(std::make_unique<State>(Options.Drift)) {
    S->Profile = Options.Profile;
    Thread = std::jthread([this](std::stop_token Token) { Run(std::move(Token)); });
}

JamClient::~JamClient() {
    Leave();
    Thread.request_stop();
    QueueCv.notify_all();
    if (Thread.joinable()) {
        Thread.join();
    }
}

void JamClient::Post(std::function<void()> Work) {
    {
        std::scoped_lock Lock(QueueMutex);
        Queue.push_back(std::move(Work));
    }
    QueueCv.notify_all();
}

JamClientSnapshot JamClient::GetSnapshot() const {
    std::scoped_lock Lock(SnapshotMutex);
    return Snapshot;
}

void JamClient::Run(std::stop_token Token) {
    State& St = *S;

    // --- helpers (Jam thread) ---
    const auto Notify = [this](JamNotice Notice) {
        if (Options.Events.OnNotice) {
            Options.Events.OnNotice(Notice);
        }
    };

    double LastPublishMs = 0.0;
    JamSyncStatus LastPublishedSync;
    bool bDirty = true;
    const auto Publish = [&](const bool bForce) {
        const double Now = SteadyMs();
        const JamSyncStatus& Sync = St.Follower.GetStatus();
        const bool bSyncChanged = Sync.State != LastPublishedSync.State || Sync.bHardSeekOnly != LastPublishedSync.bHardSeekOnly
                                  || Sync.bUnavailableHere != LastPublishedSync.bUnavailableHere || std::abs(Sync.Rate - LastPublishedSync.Rate) > 1e-4;
        if (!bForce && !bDirty && !bSyncChanged && Now - LastPublishMs < 1000.0) {
            return;
        }
        bDirty = false;
        LastPublishMs = Now;
        LastPublishedSync = Sync;
        JamClientSnapshot Snap;
        switch (St.Stage) {
            case Phase::Idle: Snap.Connection = JamConnectionState::Idle; break;
            case Phase::Handshake:
            case Phase::AwaitProof:
            case Phase::AwaitWelcome: Snap.Connection = St.bEverConnected ? JamConnectionState::Reconnecting : JamConnectionState::Connecting; break;
            case Phase::Live: Snap.Connection = JamConnectionState::Connected; break;
            case Phase::Backoff: Snap.Connection = JamConnectionState::Reconnecting; break;
            case Phase::Ended: Snap.Connection = JamConnectionState::Ended; break;
        }
        Snap.Room = St.Room;
        Snap.bHasRoom = St.bHasRoom;
        Snap.SelfId = St.SelfId;
        Snap.bIsHost = St.bIsHost;
        Snap.ShareLink = St.JoinToken.empty() ? std::string{} : JamLink::BuildShareLink(St.JoinToken);
        Snap.ServerUrl = St.ServerUrl;
        Snap.ServerLabel = St.Target.Label;
        if (St.Stage != Phase::Idle) {
            Snap.ServerTrust = !St.Target.Trust.IsPinned() ? JamServerTrustState::Unverified
                               : St.Verified          ? JamServerTrustState::Verified
                                                      : JamServerTrustState::Verifying;
        }
        if (St.Verified) {
            Snap.ServerKeyFingerprint = JamServerAuth::Fingerprint(St.Verified->PublicKey);
            Snap.bServerChannelBound = St.Verified->bChannelBound;
        }
        Snap.Sync = Sync;
        Snap.bResyncing = St.Seq.IsAwaitingSnapshot() || Sync.State == JamSyncState::Resyncing || Snap.Connection == JamConnectionState::Reconnecting;
        Snap.Limits = St.Limits;
        Snap.ClockRttMs = St.Clock.GetBestRttMs();
        Snap.EndReason = St.EndReason;
        {
            std::scoped_lock Lock(SnapshotMutex);
            Snapshot = Snap;
        }
        if (Options.Events.OnStateChanged) {
            Options.Events.OnStateChanged(Snap);
        }
    };

    const auto Send = [&](const std::string_view Type, const nlohmann::json& Payload) -> bool {
        if (!St.Socket) {
            return false;
        }
        Result<std::string> Frame = JamProtocol::BuildClientFrame(Type, Payload, ++St.ClientSeq, WallMs());
        if (!Frame) {
            YTM_LOG(LogJam, Warning, "Not sending {}: {}", Type, Frame.error().Message);
            return false;
        }
        if (Result<void> Sent = St.Socket->SendText(*Frame); !Sent) {
            YTM_LOG(LogJam, Info, "Send {} failed: {}", Type, Sent.error().Message);
            return false;
        }
        St.LastSendMs = SteadyMs();
        return true;
    };

    // Asks for a fresh snapshot. The seq is kept so an error answering it (a server that couldn't
    // read the room) asks again instead of leaving the copy stale until the next reconnect.
    const auto RequestResync = [&] {
        St.bResyncRequested = true;
        St.ResyncAtMs = 0.0;
        St.ResyncSeq = Send("resync", nlohmann::json::object()) ? St.ClientSeq : 0;
        bDirty = true;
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
        ++St.Generation; // anything still queued from that reader is stale
    };

    const auto EndJam = [&](const std::string& Reason, const bool bNotify) {
        CloseSocket(1000);
        St.Stage = Phase::Ended;
        St.EndReason = Reason;
        St.Follower.Reset();
        St.Playhead.reset();
        St.WakeAtMs.reset();
        St.HostTokenToClaim.clear();
        St.HostToken.clear();
        St.ParticipantToken.clear();
        if (Options.Player) {
            Options.Player->Release();
        }
        bDirty = true;
        if (bNotify) {
            Notify({.Type = JamNotice::Kind::Ended, .Text = Reason});
        }
        YTM_LOG(LogJam, Info, "Jam ended");
    };

    const auto OpenSocket = [&]() -> bool {
        CloseSocket(1000);
        const std::string Url = St.Address.WebSocketUrl(St.WsPath);
        Result<std::unique_ptr<IJamWebSocket>> Opened = Options.Transport->Connect(Url, Options.ConnectTimeout);
        if (!Opened) {
            YTM_LOG(LogJam, Info, "Jam socket failed: {}", Opened.error().Message);
            return false;
        }
        St.Socket = std::move(*Opened);
        St.Seq.Reset();
        St.ClientSeq = 0;
        St.PendingPings.clear();
        // Answers to commands on the old socket never come; the snapshot after the reconnect
        // shows what landed, and the user decides what to repeat.
        St.Unanswered.clear();
        St.Resends.clear();
        St.bServerTakesCmdId = true; // a reconnect can land on another (newer) server
        St.ResyncSeq = 0;
        St.ResyncAtMs = 0.0;
        St.ResyncFailures = 0;
        St.Stage = Phase::Handshake;
        St.HandshakeDeadlineMs = SteadyMs() + 10'000.0;
        St.LastReceiveMs = SteadyMs();
        const std::uint64_t Gen = ++St.Generation;
        IJamWebSocket* Raw = St.Socket.get();
        St.Reader = std::jthread([this, Raw, Gen](std::stop_token) {
            for (;;) {
                Result<JamWsMessage> Got = Raw->Receive(JamProtocol::MaxInboundFrameBytes);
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
        if (St.ReconnectAttempt >= Options.MaxReconnectAttempts) {
            EndJam("Couldn't reach the Jam server. Try joining again later.", true);
            return;
        }
        const double Base = std::min(15'000.0, 500.0 * std::pow(2.0, St.ReconnectAttempt));
        std::uniform_real_distribution<double> Jitter(0.7, 1.3);
        St.ReconnectAtMs = std::max(SteadyMs() + Base * Jitter(St.Random), St.HoldReconnectUntilMs);
        ++St.ReconnectAttempt;
        if (St.Stage != Phase::Backoff) {
            St.DisconnectedAtMs = SteadyMs();
        }
        St.Stage = Phase::Backoff;
        bDirty = true;
    };

    const auto RequireLive = [&]() -> bool {
        if (St.Stage == Phase::Live) {
            return true;
        }
        Notify({.Type = JamNotice::Kind::Error, .Text = "Not connected to the Jam right now."});
        return false;
    };

    const auto RequireHost = [&]() -> bool {
        if (!RequireLive()) {
            return false;
        }
        if (!St.bIsHost) {
            Notify({.Type = JamNotice::Kind::Error, .Text = "Only the host can do that."});
            return false;
        }
        return true;
    };

    // hello: the first frame that carries anything about us (name, avatar, channel, our key).
    const auto SendHello = [&] {
        nlohmann::json Hello = {{"protocol", JamProtocol::Version},
                                {"join_token", St.JoinToken},
                                {"public_key", Options.Identity->GetPublicKey()},
                                {"signature", Options.Identity->SignHello(St.SessionId, St.ChallengeNonce)},
                                {"display_name", St.Profile.DisplayName.empty() ? std::string("Listener") : St.Profile.DisplayName.substr(0, 200)}};
        if (!St.Profile.AvatarUrl.empty() && St.Profile.AvatarUrl.size() <= 1024) {
            Hello["avatar_url"] = St.Profile.AvatarUrl;
        }
        if (!St.Profile.ChannelId.empty() && St.Profile.ChannelId.size() <= 64) {
            Hello["channel_id"] = St.Profile.ChannelId;
        }
        if (!St.HostTokenToClaim.empty()) {
            Hello["host_token"] = St.HostTokenToClaim;
        }
        if (!Send("hello", Hello)) {
            ScheduleReconnect();
            return;
        }
        St.Stage = Phase::AwaitWelcome;
        bDirty = true;
    };

    // --- inbound frame handling ---
    const auto HandleFrame = [&](const std::string& Text) {
        Result<JamServerFrame> Parsed = JamProtocol::ParseServerFrame(Text);
        if (!Parsed) {
            // Never log the content: it is hostile until validated. The type name is safe (pattern-checked).
            YTM_LOG(LogJam, Warning, "Dropped a server frame: {}", Parsed.error().Code == ErrorCode::NotFound ? "unknown type " + Parsed.error().Message
                                                                                                               : std::string(ErrorCodeToString(Parsed.error().Code)));
            return;
        }
        JamServerFrame& F = *Parsed;
        const nlohmann::json& P = F.Payload;
        St.LastReceiveMs = SteadyMs();
        // Before hello only the handshake frames mean anything; for a pinned server nothing it
        // says is taken in until it has proven its key (ADR-0190).
        if ((St.Stage == Phase::Handshake || St.Stage == Phase::AwaitProof) && F.Type != "challenge" && F.Type != "server_proof" && F.Type != "error") {
            YTM_LOG(LogJam, Info, "Ignored {} before the handshake", F.Type);
            return;
        }

        if (F.Type == "state_snapshot") {
            St.Seq.OnSnapshot(F.Seq);
            St.Room = JamProtocol::DecodeRoom(P["room"]);
            St.bHasRoom = true;
            St.bResyncRequested = false;
            St.ResyncSeq = 0;
            St.ResyncAtMs = 0.0;
            St.ResyncFailures = 0;
            St.bIsHost = !St.SelfId.empty() && St.Room.HostId == St.SelfId;
            bDirty = true;
            return;
        }
        const SeqTracker::Verdict V = St.Seq.OnFrame(JamProtocol::SeqKindOf(F.Type), F.Seq);
        if (V == SeqTracker::Verdict::Gap && !St.bResyncRequested) {
            YTM_LOG(LogJam, Info, "seq gap ({} after {}): resync", F.Seq, St.Seq.GetLast());
            RequestResync();
        }
        if (V == SeqTracker::Verdict::Drop || (V == SeqTracker::Verdict::Gap && JamProtocol::SeqKindOf(F.Type) == JamSeqKind::State)) {
            return;
        }

        if (F.Type == "challenge") {
            if (St.Stage != Phase::Handshake) {
                return;
            }
            St.ChallengeNonce = P["nonce"].get<std::string>();
            if (St.Target.Trust.IsPinned()) {
                // ADR-0190: the server proves its key on this socket before anything personal goes out.
                Result<std::string> Nonce = JamServerAuth::NewNonce();
                if (!Nonce) {
                    YTM_LOG(LogJam, Error, "No random nonce for server verification: {}", Nonce.error().Message);
                    EndJam(std::string(JamServerAuth::FailureText), true);
                    return;
                }
                St.PendingNonce = *Nonce;
                if (!Send("server_auth", {{"nonce", St.PendingNonce}})) {
                    ScheduleReconnect();
                    return;
                }
                St.Stage = Phase::AwaitProof;
                bDirty = true;
                return;
            }
            SendHello();
            return;
        }
        if (F.Type == "server_proof") {
            if (St.Stage != Phase::AwaitProof || !St.Socket) {
                return; // unasked-for: ignore
            }
            Result<JamServerAuthResult> Proven = JamServerAuth::Verify(St.Target.Trust, JamServerAuth::ContextWs, St.SessionId, St.PendingNonce,
                                                                       St.Socket->GetTlsCertSha256(), St.Address.bSecure, P);
            St.PendingNonce.clear();
            if (!Proven) {
                YTM_LOG(LogJam, Warning, "Jam server {} failed verification on the socket: {}", St.Target.Label, Proven.error().Message);
                EndJam(std::string(JamServerAuth::FailureText), true);
                return;
            }
            YTM_LOG(LogJam, Info, "Jam server {} verified (key {}{})", St.Target.Label, JamServerAuth::Fingerprint(Proven->PublicKey),
                    Proven->bChannelBound ? ", bound to its TLS certificate" : "");
            St.Verified = std::move(*Proven);
            SendHello();
            return;
        }
        if (F.Type == "welcome") {
            if (St.Stage != Phase::AwaitWelcome) {
                return; // never before our hello (a pinned server must prove itself first)
            }
            St.Stage = Phase::Live;
            St.SelfId = P["participant_id"].get<std::string>();
            St.ParticipantToken = P["participant_token"].get<std::string>();
            St.bIsHost = P["is_host"].get<bool>();
            St.Limits = JamProtocol::DecodeLimits(P["limits"]);
            St.ChatBucket = {static_cast<double>(St.Limits.ChatBurst), St.Limits.ChatPerSec, static_cast<double>(St.Limits.ChatBurst), SteadyMs()};
            St.ReactionBucket = {static_cast<double>(St.Limits.ReactionBurst), St.Limits.ReactionPerSec, static_cast<double>(St.Limits.ReactionBurst), SteadyMs()};
            St.HostTokenToClaim.clear(); // claimed (or refused) once; reconnects keep the seat by key
            if (St.bEverConnected) {
                Notify({.Type = JamNotice::Kind::Info, .Text = "Reconnected to the Jam."});
            }
            St.bEverConnected = true;
            St.ReconnectAttempt = 0;
            St.PingBurstLeft = 8;
            St.NextPingMs = SteadyMs();
            St.NextRefreshMs = SteadyMs() + 30'000.0;
            St.NextPulseMs = SteadyMs() + 1000.0;
            YTM_LOG(LogJam, Info, "Joined the Jam ({})", St.bIsHost ? "host" : "guest");
            bDirty = true;
            return;
        }
        if (F.Type == "pong") {
            const auto Id = P["ping_id"].get<std::uint32_t>();
            double T0 = P["client_ts"].get<double>();
            if (const auto It = St.PendingPings.find(Id); It != St.PendingPings.end()) {
                T0 = It->second;
                St.PendingPings.erase(It);
            }
            St.Clock.AddSample(T0, SteadyMs(), P["server_time_ms"].get<double>());
            return;
        }
        if (F.Type == "state_delta") {
            if (Result<void> Applied = JamRoom::ApplyDelta(St.Room, P); !Applied) {
                YTM_LOG(LogJam, Info, "Local room copy diverged ({}): resync", Applied.error().Message);
                RequestResync();
            }
            bDirty = true;
            return;
        }
        if (F.Type == "playhead") {
            St.Playhead = JamPlayheadSample{.ItemId = P["item_id"].get<std::string>(),
                                            .PosMs = P["pos_ms"].get<std::int64_t>(),
                                            .SampledAtServerMs = P["sampled_at_server_ms"].get<std::int64_t>(),
                                            .bPlaying = P["playing"].get<bool>(),
                                            .ReceivedLocalMs = SteadyMs()};
            return;
        }
        if (F.Type == "reaction_burst") {
            std::vector<JamReaction> Burst;
            for (const nlohmann::json& R : P["reactions"]) {
                JamReaction One{.Emoji = R["emoji"].get<std::string>(), .Count = R["count"].get<int>(), .From = {}};
                for (const nlohmann::json& From : R["from"]) {
                    One.From.push_back(From.get<std::string>());
                }
                Burst.push_back(std::move(One));
            }
            if (Options.Events.OnReactions) {
                Options.Events.OnReactions(Burst);
            }
            return;
        }
        if (F.Type == "chat_message") {
            const JamChatMessage Message = JamRoom::ApplyChat(St.Room, P);
            if (Options.Events.OnChat) {
                Options.Events.OnChat(Message);
            }
            bDirty = true;
            return;
        }
        if (F.Type == "host_changed") {
            JamRoom::ApplyHostChanged(St.Room, P);
            St.bIsHost = !St.SelfId.empty() && St.Room.HostId == St.SelfId;
            bDirty = true;
            return;
        }
        if (F.Type == "host_granted") {
            St.HostToken = P["host_token"].get<std::string>();
            St.bIsHost = true;
            Notify({.Type = JamNotice::Kind::HostGranted, .Text = "You're the DJ now"});
            bDirty = true;
            return;
        }
        if (F.Type == "participant_joined") {
            JamRoom::ApplyJoined(St.Room, P);
            bDirty = true;
            return;
        }
        if (F.Type == "participant_left") {
            JamRoom::ApplyLeft(St.Room, P);
            bDirty = true;
            return;
        }
        // The retry-safe command this ack or error answers, if we are tracking it.
        std::optional<State::SentCommand> Answered;
        if (F.Type == "ack" || F.Type == "error") {
            if (const auto ReSeq = P.find("re_seq"); ReSeq != P.end() && ReSeq->is_number_integer() && ReSeq->get<std::int64_t>() >= 0) {
                if (const auto It = St.Unanswered.find(ReSeq->get<std::uint64_t>()); It != St.Unanswered.end()) {
                    Answered = std::move(It->second);
                    St.Unanswered.erase(It);
                }
            }
        }
        if (F.Type == "error") {
            const std::string Code = P["code"].get<std::string>();
            if (St.ResyncSeq != 0 && P.contains("re_seq") && P["re_seq"].is_number_integer() && P["re_seq"].get<std::int64_t>() == static_cast<std::int64_t>(St.ResyncSeq)) {
                // The snapshot we asked for didn't come: ask again shortly, then reconnect (the
                // welcome brings a snapshot too) rather than follow a stale copy of the room.
                St.ResyncSeq = 0;
                if (++St.ResyncFailures > MaxResyncFailures) {
                    YTM_LOG(LogJam, Info, "resync refused {} times ({}): reconnecting", St.ResyncFailures - 1, Code);
                    ScheduleReconnect();
                    return;
                }
                const std::int64_t Wait = std::clamp<std::int64_t>(P.value("retry_after_ms", std::int64_t{1000}), 250, 5000);
                YTM_LOG(LogJam, Info, "resync refused ({}): asking again in {} ms", Code, Wait);
                St.ResyncAtMs = SteadyMs() + static_cast<double>(Wait);
                return;
            }
            if (Code == "bad_request" && Answered && St.bServerTakesCmdId && Answered->Payload.contains("cmd_id") &&
                P.value("message", std::string()).find("unknown property") != std::string::npos) {
                // A server from before ADR-0239 doesn't know cmd_id and applied nothing: send it
                // as that server expects, and stop adding the field on this socket.
                YTM_LOG(LogJam, Info, "The Jam server doesn't take cmd_id: sending {} without it", Answered->Type);
                St.bServerTakesCmdId = false;
                Answered->Payload.erase("cmd_id");
                SendNow(Answered->Type, Answered->Payload, Answered->Attempt);
                return;
            }
            if (Code == "internal") {
                // The server couldn't complete it, and may or may not have saved it (ADR-0239). A
                // command that ends in the same state when applied twice goes again; anything
                // else is the user's call, after a look at the room.
                if (Answered && Answered->Attempt < MaxCommandRetries) {
                    const std::int64_t Wait = std::clamp<std::int64_t>(P.value("retry_after_ms", std::int64_t{1000}), 250, 5000);
                    ++Answered->Attempt;
                    YTM_LOG(LogJam, Info, "{} hit a Jam server error: sending it again in {} ms ({}/{})", Answered->Type, Wait, Answered->Attempt, MaxCommandRetries);
                    St.Resends.emplace_back(SteadyMs() + static_cast<double>(Wait), std::move(*Answered));
                    return;
                }
                Notify({.Type = JamNotice::Kind::Error,
                        .Text = Answered ? "The Jam server had a problem, so that didn't go through. Try again in a moment."
                                         : "The Jam server had a problem, so that may not have gone through. Check before trying it again."});
                return;
            }
            if (Answered && Answered->Attempt > 0 && (Code == "not_found" || Code == "forbidden" || Code == "conflict")) {
                // A re-send refused because an earlier attempt landed after all (the item is
                // already gone, the seat already handed over): the user's intent happened.
                YTM_LOG(LogJam, Info, "{} re-send refused ({}): the first attempt had landed", Answered->Type, Code);
                return;
            }
            if (Code == "rate_limited") {
                Notify({.Type = JamNotice::Kind::RateLimited, .Text = ErrorText(Code), .RetryAfterMs = P.value("retry_after_ms", std::int64_t{1000})});
            } else if (Code == "denied") {
                St.EndReason = CloseReasonText(4003);
            } else {
                Notify({.Type = JamNotice::Kind::Error, .Text = ErrorText(Code)});
            }
            return;
        }
        if (F.Type == "room_closed") {
            St.EndReason = "The Jam has ended.";
            return; // the 4004 close follows
        }
        if (F.Type == "join_token_rotated") {
            St.JoinToken = P["join_token"].get<std::string>();
            Notify({.Type = JamNotice::Kind::Info, .Text = "New Jam link ready. The old one no longer lets new people in."});
            bDirty = true;
            return;
        }
        // ack: nothing to do.
    };

    const auto HandleClose = [&](const std::uint16_t Code) {
        YTM_LOG(LogJam, Info, "Jam socket closed ({})", Code);
        // A pinned server that answers server_auth by refusing (a server without a key, or one
        // from before server auth: 4001) failed verification. Never fall back to a plain hello.
        if (St.Stage == Phase::AwaitProof && (Code >= 4000 || Code == 1002 || Code == 1003 || Code == 1008 || Code == 1009)) {
            YTM_LOG(LogJam, Warning, "Jam server {} failed verification on the socket: closed ({}) instead of proving its key", St.Target.Label, Code);
            EndJam(std::string(JamServerAuth::FailureText), true);
            return;
        }
        switch (Code) {
            case 4001:
            case 4003:
            case 4004:
            case 4005:
                EndJam(St.EndReason.empty() ? CloseReasonText(Code) : St.EndReason, true);
                return;
            case 4008:
                Notify({.Type = JamNotice::Kind::Error, .Text = "Too many messages: reconnecting."});
                break;
            default:
                break;
        }
        if (St.Stage == Phase::Ended || St.Stage == Phase::Idle) {
            CloseSocket(1000);
            return;
        }
        ScheduleReconnect();
    };

    // --- the loop ---
    while (!Token.stop_requested()) {
        std::deque<std::function<void()>> Work;
        std::deque<std::unique_ptr<Inbound>> Frames;
        {
            std::unique_lock Lock(QueueMutex);
            double Deadline = SteadyMs() + 100.0;
            if (St.WakeAtMs) {
                Deadline = std::min(Deadline, *St.WakeAtMs);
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
        // --- connection upkeep ---
        if ((St.Stage == Phase::Handshake || St.Stage == Phase::AwaitProof || St.Stage == Phase::AwaitWelcome) && Now > St.HandshakeDeadlineMs) {
            ScheduleReconnect();
        }
        if (St.Stage == Phase::Backoff && Now >= St.ReconnectAtMs) {
            if (!OpenSocket()) {
                ScheduleReconnect();
            }
        }
        if (St.Stage == Phase::Live) {
            if (Now - St.LastReceiveMs > static_cast<double>(Options.DeadAfter.count())) {
                YTM_LOG(LogJam, Info, "Jam socket silent for {} ms: reconnecting", static_cast<long long>(Now - St.LastReceiveMs));
                ScheduleReconnect();
            } else {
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
                // Keep-alive (also a clock sample). Keyed on what we *received*: a host hears nothing
                // back for its own pulses, so its sends must not count as liveness.
                if (St.PingBurstLeft == 0 && Now - St.LastReceiveMs > 4000.0 && Now - St.LastKeepAliveMs > 2000.0) {
                    St.LastKeepAliveMs = Now;
                    SendPing();
                }
                if (St.ResyncAtMs > 0.0 && Now >= St.ResyncAtMs) {
                    RequestResync();
                }
                // ADR-0239: re-sends after an `internal` error, each as a new frame (a new seq).
                if (!St.Resends.empty()) {
                    std::vector<std::pair<double, State::SentCommand>> Due;
                    std::erase_if(St.Resends, [&](std::pair<double, State::SentCommand>& One) {
                        if (One.first > Now) {
                            return false;
                        }
                        Due.push_back(std::move(One));
                        return true;
                    });
                    for (auto& [At, Command] : Due) {
                        SendNow(Command.Type, Command.Payload, Command.Attempt);
                    }
                }
            }
        }

        // --- sync ---
        if (St.bHasRoom && (St.Stage == Phase::Live || St.Stage == Phase::Backoff || St.Stage == Phase::Handshake || St.Stage == Phase::AwaitProof || St.Stage == Phase::AwaitWelcome)) {
            JamFollowInput In;
            In.Room = &St.Room;
            In.Playhead = St.Playhead;
            In.LocalNowMs = Now;
            In.OffsetMs = St.Clock.OffsetAt(Now);
            In.ServerNowMs = Now + In.OffsetMs;
            In.bIsHost = St.bIsHost;
            In.bConnected = St.Stage == Phase::Live && St.Clock.HasOffset();
            In.DisconnectedForMs = St.Stage == Phase::Live ? 0.0 : Now - St.DisconnectedAtMs;
            In.bAwaitingSnapshot = St.Seq.IsAwaitingSnapshot();
            In.TransitionLeadMs = St.Limits.TransitionLeadMs;
            if (St.Clock.HasOffset()) {
                const JamFollowOutput Out = St.Follower.Tick(In, Options.Player);
                St.WakeAtMs = Out.WakeAtLocalMs;
                if (Out.SkipFromItemId && St.Stage == Phase::Live) {
                    Send("playback", {{"action", "skip"}, {"from_item_id", *Out.SkipFromItemId}});
                }
                if (Out.bSendPlay && St.Stage == Phase::Live) {
                    Send("playback", {{"action", "play"}});
                }
            }
            // 10.6.2: the host's pulse, read from the local sample clock.
            if (St.bIsHost && St.Stage == Phase::Live && Options.Player && St.Room.NowPlaying && Now >= St.NextPulseMs && St.Clock.HasOffset()) {
                St.NextPulseMs = Now + 1000.0;
                const JamLocalState L = Options.Player->GetLocalState();
                const double ReadAt = SteadyMs();
                if (L.VideoId == St.Room.NowPlaying->Track.VideoId && (L.State == PlayerState::Playing || L.State == PlayerState::Paused)) {
                    const std::int64_t Pos = std::clamp<std::int64_t>(L.PositionMs, 0, 86'400'000);
                    const auto Sampled = static_cast<std::int64_t>(std::llround(St.Clock.ServerNow(ReadAt)));
                    Send("playhead", {{"item_id", St.Room.NowPlaying->ItemId},
                                      {"pos_ms", Pos},
                                      {"sampled_at_server_ms", std::max<std::int64_t>(0, Sampled)},
                                      {"playing", L.State == PlayerState::Playing}});
                }
            }
        }
        Publish(false);
    }

    // Shutdown: say goodbye if still connected, and hand local playback back.
    if (St.Stage == Phase::Live) {
        Send("leave", nlohmann::json::object());
    }
    CloseSocket(1000);
    if (Options.Player && St.Stage != Phase::Idle && St.Stage != Phase::Ended) {
        Options.Player->Release();
    }
}

// --- Public commands (queued) ---

std::vector<JamServerTarget> JamClient::OrderServers(const JamServerPlan& Plan) {
    if (!Plan.bByLatency || Plan.Servers.size() < 2) {
        return Plan.Servers;
    }
    std::string Key;
    for (const JamServerTarget& One : Plan.Servers) {
        Key += One.Url;
        Key += '\n';
    }
    std::vector<std::string> Order;
    if (Key == LatencyKey) {
        Order = LatencyOrder;
    } else {
        // Once per JamClient (so once per app run): one /meta round-trip pair per server, in turn.
        // Unsigned (ADR-0190): it sends nothing about us and only orders servers that must each
        // still prove their key.
        std::vector<JamServerProbe> Probes;
        bool bAnyAnswered = false;
        for (const JamServerTarget& One : Plan.Servers) {
            Probes.push_back({.Url = One.Url, .RttMs = JamServers::MeasureRtt(*Options.Transport, One.Url, std::chrono::seconds(3))});
            bAnyAnswered = bAnyAnswered || Probes.back().RttMs.has_value();
            YTM_LOG(LogJam, Info, "Jam server {}: {}", One.Url, Probes.back().RttMs ? std::format("{:.0f} ms", *Probes.back().RttMs) : std::string("no answer"));
        }
        Order = JamServers::OrderByLatency(Probes);
        if (bAnyAnswered) {
            // Nothing answered (offline): measure again next time instead of keeping a meaningless order.
            LatencyKey = Key;
            LatencyOrder = Order;
        }
    }
    std::vector<JamServerTarget> Out;
    for (const std::string& Url : Order) {
        if (const auto It = std::ranges::find(Plan.Servers, Url, &JamServerTarget::Url); It != Plan.Servers.end()) {
            Out.push_back(*It);
        }
    }
    return Out;
}

Result<JamServerAuthResult> JamClient::AuthenticateRest(const JamServerTarget& Target, const JamServerAddress& Address) {
    Result<std::string> Nonce = JamServerAuth::NewNonce();
    if (!Nonce) {
        return MakeError(ErrorCode::CryptoError, "no random nonce");
    }
    const nlohmann::json Body = {{"nonce", *Nonce}};
    Result<JamHttpResponse> Response = Options.Transport->Request("POST", Address.HttpUrl("/v1/server-auth"), Body.dump(), std::chrono::seconds(10));
    if (!Response) {
        return std::unexpected(Response.error());
    }
    if (Response->Status == 429 || Response->Status == 503) {
        return MakeError(ErrorCode::RateLimited, "server busy");
    }
    if (Response->Status != 200) {
        // 404: a server without an identity key, or one from before server auth.
        return MakeError(ErrorCode::CryptoError, std::format("no signed answer (HTTP {})", Response->Status));
    }
    Result<nlohmann::json> Json = ParseJson(Response->Body, JsonLimits{.MaxDepth = 8, .MaxBytes = IJamTransport::MaxBodyBytes});
    if (!Json || !JamProtocol::Validate("rest", "ServerAuthResponse", *Json)) {
        return MakeError(ErrorCode::CryptoError, "malformed proof");
    }
    return JamServerAuth::Verify(Target.Trust, JamServerAuth::ContextRest, "", *Nonce, Response->TlsCertSha256, Address.bSecure, *Json);
}

void JamClient::Create(const std::string& ServerUrl, const std::string& RoomName) {
    Create(JamServerPlan{.Servers = {{.Url = ServerUrl, .Label = ServerUrl, .Trust = {}}}}, RoomName);
}

void JamClient::Create(JamServerPlan Plan, const std::string& RoomName) {
    Post([this, Plan = std::move(Plan), RoomName] {
        State& St = *S;
        const auto Fail = [&](const std::string& Why) {
            St.Stage = Phase::Ended;
            St.EndReason = Why;
            if (Options.Events.OnNotice) {
                Options.Events.OnNotice({.Type = JamNotice::Kind::Ended, .Text = Why});
            }
            std::scoped_lock Lock(SnapshotMutex);
            Snapshot.Connection = JamConnectionState::Ended;
            Snapshot.EndReason = Why;
        };
        if (Plan.Servers.empty()) {
            Fail("No Jam server is set. Add one in Settings.");
            return;
        }
        if (St.Stage == Phase::Live || St.Stage == Phase::Backoff || St.Stage == Phase::Handshake || St.Stage == Phase::AwaitProof || St.Stage == Phase::AwaitWelcome) {
            if (Options.Events.OnNotice) {
                Options.Events.OnNotice({.Type = JamNotice::Kind::Error, .Text = "Leave the current Jam first."});
            }
            return;
        }
        nlohmann::json Body = nlohmann::json::object();
        if (!RoomName.empty()) {
            Body["room_name"] = RoomName.substr(0, 80);
        }
        std::string LastError = "Couldn't reach the Jam server. Check the server URL in Settings.";
        bool bVerifyFailed = false;
        for (const JamServerTarget& Target : OrderServers(Plan)) {
            Result<JamServerAddress> Address = JamLink::ParseServerUrl(Target.Url);
            if (!Address) {
                LastError = Address.error().Message;
                continue;
            }
            // ADR-0190: a pinned server proves its key before it hears anything from us (the
            // room name included). A failure moves on to the next server, never to an unverified
            // request to this one.
            std::optional<JamServerAuthResult> Verified;
            if (Target.Trust.IsPinned()) {
                Result<JamServerAuthResult> Auth = AuthenticateRest(Target, *Address);
                if (!Auth) {
                    if (Auth.error().Code == ErrorCode::CryptoError) {
                        YTM_LOG(LogJam, Warning, "Jam server {} failed verification: {}", Target.Label, Auth.error().Message);
                        bVerifyFailed = true;
                    } else {
                        LastError = Auth.error().Code == ErrorCode::RateLimited ? "The Jam server is busy: try again in a minute."
                                                                                : "Couldn't reach the Jam server. Check the server URL in Settings.";
                    }
                    continue;
                }
                Verified = std::move(*Auth);
            }
            Result<JamHttpResponse> Response = Options.Transport->Request("POST", Address->HttpUrl("/v1/rooms"), Body.dump(), std::chrono::seconds(10));
            if (!Response) {
                LastError = "Couldn't reach the Jam server. Check the server URL in Settings.";
                continue;
            }
            if (Verified && !JamServerAuth::CertificateMatches(*Verified, Response->TlsCertSha256, Address->bSecure)) {
                YTM_LOG(LogJam, Warning, "Jam server {} failed verification: CreateRoom came from a certificate its key didn't vouch for", Target.Label);
                bVerifyFailed = true;
                continue;
            }
            if (Response->Status == 429) {
                Fail("The Jam server is busy: wait a minute before starting another Jam.");
                return;
            }
            Result<nlohmann::json> Json = ParseJson(Response->Body, JsonLimits{.MaxDepth = 8, .MaxBytes = IJamTransport::MaxBodyBytes});
            if (Response->Status != 201 || !Json || !JamProtocol::Validate("rest", "CreateRoomResponse", *Json)) {
                LastError = "The Jam server didn't create a room. Is this an Unrecorded Jam server?";
                continue;
            }
            const std::string WsPath = (*Json)["ws_path"].get<std::string>();
            if (!JamLink::IsSafeWsPath(WsPath)) {
                LastError = "The Jam server sent an unexpected address.";
                continue;
            }
            St = State(Options.Drift);
            St.Profile = Options.Profile;
            St.Address = *Address;
            St.ServerUrl = Target.Url;
            St.Target = Target;
            St.Verified = std::move(Verified);
            St.SessionId = (*Json)["session_id"].get<std::string>();
            St.JoinToken = (*Json)["join_token"].get<std::string>();
            St.HostTokenToClaim = (*Json)["host_token"].get<std::string>();
            St.WsPath = WsPath;
            St.Stage = Phase::Backoff;
            St.ReconnectAtMs = 0.0; // connect on this loop pass
            St.DisconnectedAtMs = SteadyMs();
            return;
        }
        Fail(bVerifyFailed ? std::string(JamServerAuth::FailureText) : LastError);
    });
}

void JamClient::Join(const std::string& ServerUrl, const std::string& LinkOrToken) {
    Join(JamServerPlan{.Servers = {{.Url = ServerUrl, .Label = ServerUrl, .Trust = {}}}}, LinkOrToken);
}

void JamClient::Join(JamServerPlan Plan, const std::string& LinkOrToken) {
    Post([this, Plan = std::move(Plan), LinkOrToken] {
        State& St = *S;
        const auto Fail = [&](const std::string& Why) {
            St.Stage = Phase::Ended;
            St.EndReason = Why;
            if (Options.Events.OnNotice) {
                Options.Events.OnNotice({.Type = JamNotice::Kind::Ended, .Text = Why});
            }
            std::scoped_lock Lock(SnapshotMutex);
            Snapshot.Connection = JamConnectionState::Ended;
            Snapshot.EndReason = Why;
        };
        if (Plan.Servers.empty()) {
            Fail("No Jam server is set. Add one in Settings.");
            return;
        }
        Result<std::string> Token = JamLink::ParseJoinInput(LinkOrToken);
        if (!Token) {
            Fail(Token.error().Message);
            return;
        }
        if (St.Stage == Phase::Live || St.Stage == Phase::Backoff || St.Stage == Phase::Handshake || St.Stage == Phase::AwaitProof || St.Stage == Phase::AwaitWelcome) {
            if (Options.Events.OnNotice) {
                Options.Events.OnNotice({.Type = JamNotice::Kind::Error, .Text = "Leave the current Jam first."});
            }
            return;
        }
        // Share links carry no server (ADR-0048): ask each candidate until one knows the token.
        bool bUnreachable = false;
        bool bVerifyFailed = false;
        std::string LastError;
        for (const JamServerTarget& Target : OrderServers(Plan)) {
            Result<JamServerAddress> Address = JamLink::ParseServerUrl(Target.Url);
            if (!Address) {
                LastError = Address.error().Message;
                continue;
            }
            // ADR-0190: the join token is a room secret; a pinned server proves its key first.
            std::optional<JamServerAuthResult> Verified;
            if (Target.Trust.IsPinned()) {
                Result<JamServerAuthResult> Auth = AuthenticateRest(Target, *Address);
                if (!Auth) {
                    if (Auth.error().Code == ErrorCode::CryptoError) {
                        YTM_LOG(LogJam, Warning, "Jam server {} failed verification: {}", Target.Label, Auth.error().Message);
                        bVerifyFailed = true;
                    } else {
                        bUnreachable = true;
                    }
                    continue;
                }
                Verified = std::move(*Auth);
            }
            Result<JamHttpResponse> Response = Options.Transport->Request("GET", Address->HttpUrl("/v1/join/" + *Token), {}, std::chrono::seconds(10));
            if (!Response) {
                bUnreachable = true;
                continue;
            }
            if (Verified && !JamServerAuth::CertificateMatches(*Verified, Response->TlsCertSha256, Address->bSecure)) {
                YTM_LOG(LogJam, Warning, "Jam server {} failed verification: ResolveJoin came from a certificate its key didn't vouch for", Target.Label);
                bVerifyFailed = true;
                continue;
            }
            if (Response->Status == 404) {
                continue;
            }
            Result<nlohmann::json> Json = ParseJson(Response->Body, JsonLimits{.MaxDepth = 8, .MaxBytes = IJamTransport::MaxBodyBytes});
            if (Response->Status != 200 || !Json || !JamProtocol::Validate("rest", "ResolveJoinResponse", *Json)) {
                LastError = "The Jam server didn't accept the link.";
                continue;
            }
            const std::string WsPath = (*Json)["ws_path"].get<std::string>();
            if (!JamLink::IsSafeWsPath(WsPath)) {
                LastError = "The Jam server sent an unexpected address.";
                continue;
            }
            St = State(Options.Drift);
            St.Profile = Options.Profile;
            St.Address = *Address;
            St.ServerUrl = Target.Url;
            St.Target = Target;
            St.Verified = std::move(Verified);
            St.SessionId = (*Json)["session_id"].get<std::string>();
            St.JoinToken = *Token;
            St.WsPath = WsPath;
            St.Stage = Phase::Backoff;
            St.ReconnectAtMs = 0.0;
            St.DisconnectedAtMs = SteadyMs();
            return;
        }
        if (bVerifyFailed) {
            Fail(std::string(JamServerAuth::FailureText));
        } else if (!LastError.empty()) {
            Fail(LastError);
        } else if (bUnreachable) {
            Fail("Couldn't reach the Jam server. Check the server URL in Settings.");
        } else {
            Fail("This Jam has ended, or the link is no longer valid.");
        }
    });
}

void JamClient::Leave() {
    Post([this] {
        State& St = *S;
        if (St.Stage == Phase::Idle || St.Stage == Phase::Ended) {
            return;
        }
        if (St.Stage == Phase::Live && St.Socket) {
            const std::string Frame = JamProtocol::BuildClientFrame("leave", nlohmann::json::object(), ++St.ClientSeq, WallMs()).value_or("");
            if (!Frame.empty()) {
                (void)St.Socket->SendText(Frame);
            }
        }
        if (St.Socket) {
            St.Socket->Close(1000);
            St.Socket->Abort();
        }
        if (St.Reader.joinable()) {
            St.Reader.join();
        }
        St.Socket.reset();
        ++St.Generation;
        St.Stage = Phase::Ended;
        St.EndReason = "You left the Jam.";
        St.Follower.Reset();
        St.HostTokenToClaim.clear();
        St.HostToken.clear();
        St.ParticipantToken.clear();
        if (Options.Player) {
            Options.Player->Release();
        }
        JamClientSnapshot Snap;
        {
            std::scoped_lock Lock(SnapshotMutex);
            Snapshot.Connection = JamConnectionState::Ended;
            Snapshot.EndReason = St.EndReason;
            Snapshot.bResyncing = false;
            Snap = Snapshot;
        }
        if (Options.Events.OnStateChanged) {
            Options.Events.OnStateChanged(Snap);
        }
    });
}

void JamClient::SetProfile(JamProfile Profile) {
    Post([this, Profile = std::move(Profile)] { S->Profile = Profile; });
}

void JamClient::DropConnectionForTest(const std::chrono::milliseconds Outage) {
    Post([this, Outage] {
        S->HoldReconnectUntilMs = SteadyMs() + static_cast<double>(Outage.count());
        if (S->Socket) {
            S->Socket->Abort();
        }
    });
}

void JamClient::CrashForTest() {
    Post([this] {
        State& St = *S;
        if (St.Socket) {
            St.Socket->Abort();
        }
        if (St.Reader.joinable()) {
            St.Reader.join();
        }
        St.Socket.reset();
        ++St.Generation;
        St.Stage = Phase::Ended;
        St.EndReason = "crashed (test)";
    });
}

void JamClient::AddToQueue(const JamTrack& Track) {
    Post([this, Track] {
        State& St = *S;
        if (St.Stage != Phase::Live) {
            if (Options.Events.OnNotice) {
                Options.Events.OnNotice({.Type = JamNotice::Kind::Error, .Text = "Not connected to the Jam right now."});
            }
            return;
        }
        JamTrack Clean = Track;
        if (Clean.Title.empty()) {
            Clean.Title = Clean.VideoId;
        }
        Clean.Title = Clean.Title.substr(0, 200);
        Clean.Artist = Clean.Artist.substr(0, 200);
        Clean.Album = Clean.Album.substr(0, 200);
        Clean.DurationMs = std::clamp<std::int64_t>(Clean.DurationMs, 0, 86'400'000);
        if (Clean.ThumbnailUrl.size() > 512 || Clean.ThumbnailUrl.size() < 9) {
            Clean.ThumbnailUrl.clear();
        }
        nlohmann::json Payload = {{"track", JamProtocol::EncodeTrack(Clean)}};
        if (St.bServerTakesCmdId) {
            Payload["cmd_id"] = NewCommandId(); // the server applies it once however often it arrives (ADR-0239)
        }
        if (!SendNow("queue_add", Payload)) {
            if (Options.Events.OnNotice) {
                Options.Events.OnNotice({.Type = JamNotice::Kind::Error, .Text = "That track can't be added to the Jam."});
            }
        }
    });
}

void JamClient::SendChat(const std::string& Text) {
    Post([this, Text] {
        State& St = *S;
        if (St.Stage != Phase::Live || !St.Socket) {
            return;
        }
        std::string Trimmed = Text;
        while (!Trimmed.empty() && (Trimmed.back() == ' ' || Trimmed.back() == '\n' || Trimmed.back() == '\r' || Trimmed.back() == '\t')) {
            Trimmed.pop_back();
        }
        if (Trimmed.empty()) {
            return;
        }
        if (const std::int64_t Wait = St.ChatBucket.Take(SteadyMs()); Wait > 0) {
            if (Options.Events.OnNotice) {
                Options.Events.OnNotice({.Type = JamNotice::Kind::RateLimited, .Text = "Slow down a little.", .RetryAfterMs = Wait});
            }
            return;
        }
        nlohmann::json Payload = {{"text", Trimmed}};
        if (St.bServerTakesCmdId) {
            Payload["cmd_id"] = NewCommandId();
        }
        if (!SendNow("chat", Payload)) {
            if (Options.Events.OnNotice) {
                Options.Events.OnNotice({.Type = JamNotice::Kind::Error, .Text = "Messages can be at most 500 characters."});
            }
        }
    });
}

void JamClient::React(const std::string& Emoji) {
    Post([this, Emoji] {
        State& St = *S;
        if (St.Stage != Phase::Live || !St.Socket) {
            return;
        }
        const auto& Set = JamReactionEmoji();
        if (std::find(Set.begin(), Set.end(), Emoji) == Set.end()) {
            return;
        }
        if (const std::int64_t Wait = St.ReactionBucket.Take(SteadyMs()); Wait > 0) {
            if (Options.Events.OnNotice) {
                Options.Events.OnNotice({.Type = JamNotice::Kind::RateLimited, .Text = "Slow down a little.", .RetryAfterMs = Wait});
            }
            return;
        }
        if (Result<std::string> Frame = JamProtocol::BuildClientFrame("reaction", {{"emoji", Emoji}}, ++St.ClientSeq, WallMs()); Frame) {
            (void)St.Socket->SendText(*Frame);
        }
    });
}

void JamClient::PostHost(std::function<void()> Body) {
    Post([this, Body = std::move(Body)] {
        const auto Notice = [this](const std::string& Text) {
            if (Options.Events.OnNotice) {
                Options.Events.OnNotice({.Type = JamNotice::Kind::Error, .Text = Text});
            }
        };
        if (S->Stage != Phase::Live) {
            Notice("Not connected to the Jam right now.");
            return;
        }
        if (!S->bIsHost) {
            Notice("Only the host can do that.");
            return;
        }
        Body();
    });
}

bool JamClient::IsRetrySafe(const std::string_view Type, const nlohmann::json& Payload) {
    if (Type == "queue_remove" || Type == "queue_move" || Type == "transfer_host" || Type == "kick") {
        return true; // by id or to an absolute place: a second application changes nothing
    }
    if (Type == "queue_add" || Type == "chat") {
        return Payload.contains("cmd_id"); // the server dedupes by cmd_id; without one it would happen twice
    }
    if (Type != "playback") {
        return false; // rotate_join_token would happen twice; the rest isn't acked
    }
    const auto Action = Payload.find("action");
    if (Action == Payload.end() || !Action->is_string()) {
        return false;
    }
    const std::string& Name = Action->get_ref<const std::string&>();
    // A bare skip would skip twice; with from_item_id the server ignores it once that item is gone.
    return Name == "play" || Name == "pause" || Name == "seek" || (Name == "skip" && Payload.contains("from_item_id"));
}

std::string JamClient::NewCommandId() {
    // 16 base64url characters (96 bits): unique per participant, which is all the server keys on.
    static constexpr std::string_view Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::uniform_int_distribution<std::size_t> Pick(0, Alphabet.size() - 1);
    std::string Id(16, 'A');
    for (char& C : Id) {
        C = Alphabet[Pick(S->Random)];
    }
    return Id;
}

bool JamClient::SendNow(const std::string_view Type, const nlohmann::json& Payload, const int Attempt) {
    State& St = *S;
    Result<std::string> Frame = JamProtocol::BuildClientFrame(Type, Payload, ++St.ClientSeq, WallMs());
    if (!Frame) {
        YTM_LOG(LogJam, Warning, "Not sending {}: {}", Type, Frame.error().Message);
        return false;
    }
    if (!St.Socket) {
        return true;
    }
    if (Result<void> Sent = St.Socket->SendText(*Frame); !Sent) {
        return true; // the socket is going; the reconnect's snapshot shows the state
    }
    if (IsRetrySafe(Type, Payload)) {
        St.Unanswered[St.ClientSeq] = State::SentCommand{.Type = std::string(Type), .Payload = Payload, .Attempt = Attempt};
        while (St.Unanswered.size() > 32) {
            St.Unanswered.erase(St.Unanswered.begin()); // never answered: forget the oldest
        }
    }
    return true;
}

void JamClient::Play() {
    PostHost([this] {
        State& St = *S;
        nlohmann::json Payload = {{"action", "play"}};
        if (Options.Player && St.Room.NowPlaying && St.Room.Playback.Status == JamPlaybackStatus::Paused) {
            const JamLocalState L = Options.Player->GetLocalState();
            if (L.VideoId == St.Room.NowPlaying->Track.VideoId) {
                Payload["pos_ms"] = std::clamp<std::int64_t>(L.PositionMs, 0, 86'400'000); // resume where the host's audio actually is
            }
        }
        SendNow("playback", Payload);
    });
}

void JamClient::Pause() {
    PostHost([this] {
        State& St = *S;
        nlohmann::json Payload = {{"action", "pause"}};
        if (Options.Player && St.Room.NowPlaying) {
            const JamLocalState L = Options.Player->GetLocalState();
            if (L.VideoId == St.Room.NowPlaying->Track.VideoId) {
                Payload["pos_ms"] = std::clamp<std::int64_t>(L.PositionMs, 0, 86'400'000);
            }
        }
        SendNow("playback", Payload);
    });
}

void JamClient::Seek(const std::int64_t PositionMs) {
    const std::int64_t Pos = std::clamp<std::int64_t>(PositionMs, 0, 86'400'000);
    PostHost([this, Pos] { SendNow("playback", {{"action", "seek"}, {"pos_ms", Pos}}); });
}

void JamClient::Skip() {
    PostHost([this] {
        nlohmann::json Payload = {{"action", "skip"}};
        if (S->Room.NowPlaying) {
            Payload["from_item_id"] = S->Room.NowPlaying->ItemId;
        }
        SendNow("playback", Payload);
    });
}

void JamClient::RemoveFromQueue(const std::string& ItemId) {
    PostHost([this, ItemId] { SendNow("queue_remove", {{"item_id", ItemId}}); });
}

void JamClient::MoveInQueue(const std::string& ItemId, const int ToIndex) {
    const int To = std::clamp(ToIndex, 0, 199);
    PostHost([this, ItemId, To] { SendNow("queue_move", {{"item_id", ItemId}, {"to_index", To}}); });
}

void JamClient::Kick(const std::string& ParticipantId) {
    PostHost([this, ParticipantId] {
        if (ParticipantId != S->SelfId) {
            SendNow("kick", {{"participant_id", ParticipantId}});
        }
    });
}

void JamClient::TransferHost(const std::string& ParticipantId) {
    PostHost([this, ParticipantId] {
        if (ParticipantId != S->SelfId) {
            SendNow("transfer_host", {{"to_participant_id", ParticipantId}});
        }
    });
}

void JamClient::RotateJoinLink() {
    PostHost([this] { SendNow("rotate_join_token", nlohmann::json::object()); });
}

} // namespace unsignedhx
