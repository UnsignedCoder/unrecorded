// `ytm-cli connect-client`: a headless Unrecorded Connect device (plan 10.10). It joins its group
// (or makes one, or pairs into one), plays on a silent simulated player and prints what happens,
// so two or three devices can be paired, hand playback to each other and be remote-controlled
// without audio or an account. Each instance needs its own YTM_DESKTOP_HOME: the group file and
// the device key live there (never the real profile when the variable is set).

#include <chrono>
#include <csignal>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "engine/Public/Connect/ConnectClient.h"
#include "engine/Public/Connect/ConnectGroupStore.h"
#include "engine/Public/Connect/SimulatedConnectPlayer.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Jam/JamIdentity.h"
#include "engine/Public/Jam/JamServerAuth.h"
#include "engine/Public/Jam/JamServers.h"
#include "engine/Public/Jam/JamTransport.h"

namespace unsignedhx {

namespace {
    volatile std::sig_atomic_t bInterrupted = 0;

    const char* ConnName(const ConnectConnectionState S) {
        switch (S) {
            case ConnectConnectionState::Off: return "off";
            case ConnectConnectionState::Connecting: return "connecting";
            case ConnectConnectionState::Connected: return "connected";
            case ConnectConnectionState::Reconnecting: return "reconnecting";
        }
        return "?";
    }

    const char* StateName(const ConnectPlayState S) {
        switch (S) {
            case ConnectPlayState::Idle: return "idle";
            case ConnectPlayState::Loading: return "loading";
            case ConnectPlayState::Playing: return "playing";
            case ConnectPlayState::Paused: return "paused";
        }
        return "?";
    }

    const char* PairName(const ConnectPairingStage S) {
        switch (S) {
            case ConnectPairingStage::None: return "none";
            case ConnectPairingStage::Starting: return "starting";
            case ConnectPairingStage::CodeShown: return "code";
            case ConnectPairingStage::Requested: return "requested";
            case ConnectPairingStage::Confirm: return "confirm";
            case ConnectPairingStage::Joining: return "joining";
            case ConnectPairingStage::JoinerConfirm: return "joiner-confirm";
            case ConnectPairingStage::Done: return "done";
            case ConnectPairingStage::Failed: return "failed";
        }
        return "?";
    }

    /** Finds a device by name (or "here"). */
    std::string DeviceByName(const ConnectSnapshot& S, const std::string& Name) {
        if (Name == "here") {
            return S.SelfId;
        }
        for (const ConnectDeviceView& D : S.Devices) {
            if (D.Name == Name || D.Id == Name) {
                return D.Id;
            }
        }
        return {};
    }
} // namespace

/** @brief Runs `ytm-cli connect-client ...`; returns the process exit code. */
int RunConnectClientCommand(const std::vector<std::string_view>& Argv) {
    std::string Server;
    std::string Name = "ytm-cli";
    std::string JoinCode;
    std::string TransferTo;
    std::string CommandTo;
    std::string Command;
    std::vector<std::string> PlayIds;
    std::vector<std::string> ServerKeys;
    bool bPair = false;
    bool bApprove = false;
    bool bLeave = false;
    double Seconds = 0.0;
    double TransferAfter = 3.0;
    for (std::size_t I = 2; I < Argv.size(); ++I) {
        const std::string_view A = Argv[I];
        const bool bHasValue = I + 1 < Argv.size();
        if (A == "--server" && bHasValue) Server = Argv[++I];
        else if (A == "--name" && bHasValue) Name = Argv[++I];
        else if (A == "--pair") bPair = true;
        else if (A == "--approve") bApprove = true;
        else if (A == "--join" && bHasValue) JoinCode = Argv[++I];
        else if (A == "--play" && bHasValue) PlayIds.emplace_back(Argv[++I]);
        else if (A == "--transfer-to" && bHasValue) TransferTo = Argv[++I];
        else if (A == "--transfer-after" && bHasValue) TransferAfter = std::stod(std::string(Argv[++I]));
        else if (A == "--command" && I + 2 < Argv.size()) {
            CommandTo = Argv[++I];
            Command = Argv[++I];
        } else if (A == "--seconds" && bHasValue) Seconds = std::stod(std::string(Argv[++I]));
        else if (A == "--leave") bLeave = true;
        else if (A == "--server-key" && bHasValue) {
            Result<std::vector<std::string>> Keys = JamServerAuth::ParsePinnedKeys(Argv[++I]);
            if (!Keys || Keys->empty()) {
                std::fprintf(stderr, "bad --server-key\n");
                return 2;
            }
            ServerKeys.insert(ServerKeys.end(), Keys->begin(), Keys->end());
        } else {
            std::fprintf(stderr, "unknown option: %.*s\n", static_cast<int>(A.size()), A.data());
            return 2;
        }
    }
    if (Server.empty()) {
        std::fprintf(stderr, "usage: ytm-cli connect-client --server <url|auto|eu-1|us-1> [--name n] [--pair [--approve]] [--join CODE]\n"
                             "       [--play videoId]... [--transfer-to <name|here> [--transfer-after s]] [--command <name> <pause|play|next|...>]\n"
                             "       [--seconds s] [--leave]   (set YTM_DESKTOP_HOME to a temp folder per instance)\n");
        return 2;
    }

    Result<JamIdentity> Key = JamIdentity::LoadOrCreate(Paths::GetNoBackupDir() / "jam-key.bin");
    if (!Key) {
        std::fprintf(stderr, "no device key: %s\n", Key.error().Message.c_str());
        return 1;
    }
    std::unique_ptr<IJamTransport> Net = CreateJamTransport();
    SimulatedConnectPlayer Player(400.0);
    ConnectClientOptions Options;
    Options.Transport = Net.get();
    Options.Player = &Player;
    Options.Identity = std::make_shared<const JamIdentity>(std::move(*Key));
    Options.GroupFile = ConnectGroupStore::DefaultFile();
    Options.DeviceName = Name;
    Options.Events.OnNotice = [](const ConnectNotice& N) {
        std::printf("notice %s%s\n", N.bError ? "(error) " : "", N.Text.c_str());
        std::fflush(stdout);
    };
    ConnectClient Client(std::move(Options));

    const bool bChoice = Server == JamServers::Auto || JamServers::FindBuiltin(Server) != nullptr;
    JamServerPlan Plan = JamServers::PlanJoin(bChoice ? Server : std::string(JamServers::Custom), Server, ServerKeys);
    if (!ServerKeys.empty()) {
        for (JamServerTarget& One : Plan.Servers) {
            One.Trust.PinnedKeys = ServerKeys;
        }
    }
    Client.Start(Plan);
    if (bLeave) {
        Client.LeaveGroup();
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        std::printf("left the group\n");
        return 0;
    }
    if (bPair) {
        Client.AddDevice();
    }
    if (!JoinCode.empty()) {
        Client.JoinWithCode(JoinCode);
    }
    std::signal(SIGINT, [](int) { bInterrupted = 1; });

    const auto Start = std::chrono::steady_clock::now();
    std::string LastLine;
    bool bPlayed = false;
    bool bTransferred = false;
    bool bCommanded = false;
    ConnectPairingStage LastPair = ConnectPairingStage::None;
    while (!bInterrupted) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        const double Elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - Start).count();
        const ConnectSnapshot S = Client.GetSnapshot();
        if (S.Pairing.Stage != LastPair) {
            LastPair = S.Pairing.Stage;
            switch (S.Pairing.Stage) {
                case ConnectPairingStage::CodeShown:
                    std::printf("pair code %s (qr %s)\n", S.Pairing.Code.c_str(), S.Pairing.QrText.c_str());
                    break;
                case ConnectPairingStage::Confirm:
                    std::printf("pair request from \"%s\": check code %s%s\n", S.Pairing.PeerName.c_str(), S.Pairing.Sas.c_str(), bApprove ? " (approving)" : "");
                    if (bApprove) {
                        Client.ApprovePairing();
                    }
                    break;
                case ConnectPairingStage::JoinerConfirm: std::printf("check code %s: approve it on the other device\n", S.Pairing.Sas.c_str()); break;
                case ConnectPairingStage::Done:
                case ConnectPairingStage::Failed: std::printf("pair %s: %s\n", PairName(S.Pairing.Stage), S.Pairing.Message.c_str()); break;
                case ConnectPairingStage::None:
                case ConnectPairingStage::Starting:
                case ConnectPairingStage::Requested:
                case ConnectPairingStage::Joining: std::printf("pair %s\n", PairName(S.Pairing.Stage)); break;
            }
        }
        std::string Line = std::string("state ") + ConnName(S.Connection);
        for (const ConnectDeviceView& D : S.Devices) {
            Line += " | " + (D.bSelf ? std::string("*") : std::string()) + D.Name + (D.bActive ? " [plays]" : "") + " " + StateName(D.State);
            if (D.Now) {
                Line += " " + D.Now->VideoId + "@" + std::to_string(D.PositionMs / 1000) + "s";
            }
        }
        if (!S.Transfer.empty()) {
            Line += " | transfer " + S.Transfer;
        }
        if (Line != LastLine) {
            // Positions move every second: print only when something else changed or every 5 s.
            std::printf("%s\n", Line.c_str());
            LastLine = Line;
        }
        std::fflush(stdout);
        if (S.Connection == ConnectConnectionState::Connected) {
            if (!bPlayed && !PlayIds.empty()) {
                bPlayed = true;
                std::vector<JamTrack> Tracks;
                for (const std::string& Id : PlayIds) {
                    Tracks.push_back({.VideoId = Id, .Title = "Test track " + Id, .Artist = "ytm-cli", .Album = {}, .DurationMs = 240'000, .ThumbnailUrl = {}});
                }
                Player.PlayTracks(Tracks, 0, {});
            }
            if (!bTransferred && !TransferTo.empty() && Elapsed >= TransferAfter) {
                const std::string Id = DeviceByName(S, TransferTo);
                if (!Id.empty()) {
                    bTransferred = true;
                    std::printf("transfer to %s\n", TransferTo.c_str());
                    Client.TransferTo(Id);
                }
            }
            if (!bCommanded && !Command.empty() && Elapsed >= TransferAfter) {
                const std::string Id = DeviceByName(S, CommandTo);
                if (!Id.empty()) {
                    bCommanded = true;
                    std::printf("command %s -> %s\n", Command.c_str(), CommandTo.c_str());
                    Client.SendCommand(Id, ConnectCommand{.Action = Command});
                }
            }
        }
        if (Seconds > 0.0 && Elapsed >= Seconds) {
            break;
        }
    }
    return 0;
}

} // namespace unsignedhx
