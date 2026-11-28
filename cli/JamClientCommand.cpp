// `ytm-cli jam-client`: a headless Jam participant (10.8.1). It joins or creates a room with a
// simulated silent player and prints what happens, so a room can be filled with test listeners,
// a host can be killed (taskkill, or --crash-after) and the sync measured without audio.

#include <chrono>
#include <cstdio>
#include <csignal>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "engine/Public/Jam/JamClient.h"
#include "engine/Public/Jam/JamIdentity.h"
#include "engine/Public/Jam/JamServerAuth.h"
#include "engine/Public/Jam/JamServers.h"
#include "engine/Public/Jam/JamTransport.h"
#include "engine/Public/Jam/SimulatedJamPlayer.h"

namespace unsignedhx {

namespace {
    volatile std::sig_atomic_t bInterrupted = 0;

    const char* ConnectionName(const JamConnectionState S) {
        switch (S) {
            case JamConnectionState::Idle: return "idle";
            case JamConnectionState::Connecting: return "connecting";
            case JamConnectionState::Connected: return "connected";
            case JamConnectionState::Reconnecting: return "reconnecting";
            case JamConnectionState::Ended: return "ended";
        }
        return "?";
    }

    const char* TrustName(const JamServerTrustState S) {
        switch (S) {
            case JamServerTrustState::None: return "none";
            case JamServerTrustState::Unverified: return "unverified";
            case JamServerTrustState::Verifying: return "verifying";
            case JamServerTrustState::Verified: return "verified";
        }
        return "?";
    }

    const char* SyncName(const JamSyncState S) {
        switch (S) {
            case JamSyncState::Idle: return "idle";
            case JamSyncState::Loading: return "loading";
            case JamSyncState::Waiting: return "waiting";
            case JamSyncState::InSync: return "in-sync";
            case JamSyncState::Correcting: return "correcting";
            case JamSyncState::Seeking: return "seeking";
            case JamSyncState::Unavailable: return "unavailable";
            case JamSyncState::OpenLoop: return "open-loop";
            case JamSyncState::Resyncing: return "resyncing";
        }
        return "?";
    }

    /** "videoId[:seconds[:title]]" to a track (11-character id; 180 s by default). */
    bool ParseTrack(const std::string_view Spec, JamTrack& Out) {
        const std::string Text(Spec);
        const std::size_t A = Text.find(':');
        Out.VideoId = Text.substr(0, A);
        Out.DurationMs = 180'000;
        Out.Title = "Test track " + Out.VideoId;
        Out.Artist = "ytm-cli";
        if (A != std::string::npos) {
            const std::size_t B = Text.find(':', A + 1);
            Out.DurationMs = std::stoll(Text.substr(A + 1, B == std::string::npos ? std::string::npos : B - A - 1)) * 1000;
            if (B != std::string::npos) {
                Out.Title = Text.substr(B + 1);
            }
        }
        return Out.VideoId.size() == 11;
    }
} // namespace

/** @brief Runs `ytm-cli jam-client ...`; returns the process exit code. */
int RunJamClientCommand(const std::vector<std::string_view>& Argv) {
    std::string Server;
    std::string JoinLink;
    std::string RoomName;
    bool bCreate = false;
    std::string Name = "ytm-cli";
    std::vector<JamTrack> Adds;
    std::vector<std::string> Chats;
    double Seconds = 0.0;
    double SkewPpm = 0.0;
    double CrashAfter = -1.0;
    std::vector<std::string> Unavailable;
    // ADR-0190: --server-key pins a key for a custom server, or replaces the built-in pins (to
    // check that a wrong key is refused). Repeatable (current and next).
    std::vector<std::string> ServerKeys;
    for (std::size_t I = 2; I < Argv.size(); ++I) {
        const std::string_view A = Argv[I];
        const bool bHasValue = I + 1 < Argv.size();
        if (A == "--server" && bHasValue) {
            Server = Argv[++I];
        } else if (A == "--join" && bHasValue) {
            JoinLink = Argv[++I];
        } else if (A == "--create") {
            bCreate = true;
            if (bHasValue && !Argv[I + 1].starts_with("--")) {
                RoomName = Argv[++I];
            }
        } else if (A == "--name" && bHasValue) {
            Name = Argv[++I];
        } else if (A == "--add" && bHasValue) {
            JamTrack T;
            if (!ParseTrack(Argv[++I], T)) {
                std::fprintf(stderr, "bad --add (want videoId[:seconds[:title]])\n");
                return 2;
            }
            Adds.push_back(T);
        } else if (A == "--chat" && bHasValue) {
            Chats.emplace_back(Argv[++I]);
        } else if (A == "--seconds" && bHasValue) {
            Seconds = std::stod(std::string(Argv[++I]));
        } else if (A == "--skew-ppm" && bHasValue) {
            SkewPpm = std::stod(std::string(Argv[++I]));
        } else if (A == "--crash-after" && bHasValue) {
            CrashAfter = std::stod(std::string(Argv[++I]));
        } else if (A == "--unavailable" && bHasValue) {
            Unavailable.emplace_back(Argv[++I]);
        } else if (A == "--server-key" && bHasValue) {
            Result<std::vector<std::string>> Keys = JamServerAuth::ParsePinnedKeys(Argv[++I]);
            if (!Keys || Keys->empty()) {
                std::fprintf(stderr, "bad --server-key: %s\n", Keys ? "empty" : Keys.error().Message.c_str());
                return 2;
            }
            ServerKeys.insert(ServerKeys.end(), Keys->begin(), Keys->end());
        } else {
            std::fprintf(stderr, "unknown option: %.*s\n", static_cast<int>(A.size()), A.data());
            return 2;
        }
    }
    if (Server.empty() || (bCreate == !JoinLink.empty())) {
        std::fprintf(stderr, "usage: ytm-cli jam-client --server <url|auto|eu-1|us-1> (--create [name] | --join <link>) [--server-key <key>] [options]\n");
        return 2;
    }

    // An in-memory key: test listeners never touch the install's jam-key.bin.
    Result<JamIdentity> Key = JamIdentity::CreateEphemeral();
    if (!Key) {
        std::fprintf(stderr, "no key: %s\n", Key.error().Message.c_str());
        return 1;
    }
    std::unique_ptr<IJamTransport> Net = CreateJamTransport();
    SimulatedJamPlayer Player;
    Player.SetClockSkewPpm(SkewPpm);
    for (const std::string& Id : Unavailable) {
        Player.MarkUnavailable(Id);
    }

    JamClientOptions Options;
    Options.Transport = Net.get();
    Options.Player = &Player;
    Options.Identity = std::make_shared<const JamIdentity>(std::move(*Key));
    Options.Profile.DisplayName = Name;
    Options.Events.OnChat = [](const JamChatMessage& M) { std::printf("chat %s: %s\n", M.DisplayName.c_str(), M.Text.c_str()); };
    Options.Events.OnReactions = [](const std::vector<JamReaction>& R) {
        for (const JamReaction& One : R) {
            std::printf("reaction %s x%d\n", One.Emoji.c_str(), One.Count);
        }
    };
    Options.Events.OnNotice = [](const JamNotice& N) { std::printf("notice %s\n", N.Text.c_str()); };
    JamClient Client(std::move(Options));
    // "auto" or a built-in id: the app's own server choice (ADR-0186); anything else is a URL.
    const bool bChoice = Server == JamServers::Auto || JamServers::FindBuiltin(Server) != nullptr;
    const std::string Choice = bChoice ? Server : std::string(JamServers::Custom);
    JamServerPlan Plan = bCreate ? JamServers::PlanCreate(Choice, Server, ServerKeys) : JamServers::PlanJoin(Choice, Server, ServerKeys);
    if (!ServerKeys.empty()) {
        for (JamServerTarget& One : Plan.Servers) {
            One.Trust.PinnedKeys = ServerKeys;
        }
    }
    for (const JamServerTarget& One : Plan.Servers) {
        std::printf("plan %s %s\n", One.Url.c_str(), One.Trust.IsPinned() ? "pinned" : "unpinned");
    }
    if (bCreate) {
        Client.Create(std::move(Plan), RoomName);
    } else {
        Client.Join(std::move(Plan), JoinLink);
    }
    std::signal(SIGINT, [](int) { bInterrupted = 1; });
    std::fflush(stdout);

    const auto Start = std::chrono::steady_clock::now();
    bool bAdded = false;
    bool bPrintedLink = false;
    while (!bInterrupted) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        const double Elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - Start).count();
        const JamClientSnapshot S = Client.GetSnapshot();
        if (S.Connection == JamConnectionState::Connected && S.bHasRoom) {
            if (!bPrintedLink && !S.ShareLink.empty()) {
                std::printf("link %s\nserver %s\n", S.ShareLink.c_str(), S.ServerUrl.c_str());
                std::printf("server-trust %s%s%s%s\n", TrustName(S.ServerTrust), S.ServerKeyFingerprint.empty() ? "" : " key ", S.ServerKeyFingerprint.c_str(),
                            S.bServerChannelBound ? " tls-bound" : "");
                bPrintedLink = true;
            }
            if (!bAdded) {
                for (const JamTrack& T : Adds) {
                    Client.AddToQueue(T);
                }
                for (const std::string& C : Chats) {
                    Client.SendChat(C);
                }
                bAdded = true;
            }
        }
        const JamLocalState L = Player.GetLocalState();
        std::printf("status t=%.0f conn=%s role=%s people=%zu item=%s pos=%lld sync=%s drift=%.0f rate=%.4f rtt=%.1f%s\n", Elapsed,
                    ConnectionName(S.Connection), S.bIsHost ? "host" : "guest", S.Room.Participants.size(), L.VideoId.empty() ? "-" : L.VideoId.c_str(),
                    static_cast<long long>(L.PositionMs), SyncName(S.Sync.State), S.Sync.DriftMs, L.Rate, S.ClockRttMs, S.bResyncing ? " resyncing" : "");
        std::fflush(stdout);
        if (S.Connection == JamConnectionState::Ended) {
            std::printf("ended %s\n", S.EndReason.c_str());
            return S.EndReason.find("left") != std::string::npos ? 0 : 3;
        }
        if (CrashAfter >= 0 && Elapsed >= CrashAfter) {
            std::printf("crash (simulated: no leave)\n");
            std::fflush(stdout);
            std::_Exit(9);
        }
        if (Seconds > 0 && Elapsed >= Seconds) {
            break;
        }
    }
    Client.Leave();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    return 0;
}

} // namespace unsignedhx
