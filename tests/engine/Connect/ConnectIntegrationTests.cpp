// Unrecorded Connect end to end (plan 10.10): real C++ ConnectClients with silent simulated
// players against the real Node server (server/jam, ephemeral port, the same process as the Jam
// integration tests). Pairing, presence, the authority rule, a transfer's timing, remote control,
// a device that starts while another plays, removal with rekey, wrong codes and a pinned server.
// Label "jam" (ctest --preset win-debug-jam); skipped when node or node_modules is missing.

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#include "engine/Public/Connect/ConnectClient.h"
#include "engine/Public/Connect/SimulatedConnectPlayer.h"
#include "engine/Public/Crypto/Ed25519.h"
#include "engine/Public/Jam/JamIdentity.h"
#include "engine/Public/Jam/JamTransport.h"
#include "tests/engine/Jam/JamServerProcess.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    bool WaitFor(const std::function<bool()>& Condition, const std::chrono::milliseconds Timeout = 8s) {
        const auto End = std::chrono::steady_clock::now() + Timeout;
        while (std::chrono::steady_clock::now() < End) {
            if (Condition()) {
                return true;
            }
            std::this_thread::sleep_for(20ms);
        }
        return Condition();
    }

    JamTrack Song(const std::string& Id) {
        return JamTrack{.VideoId = Id, .Title = "Song " + Id, .Artist = "Artist", .Album = {}, .DurationMs = 240'000, .ThumbnailUrl = "https://i.ytimg.com/vi/" + Id + "/hq.jpg"};
    }

    /** One device: its own key, its own group file, a silent player. */
    struct Device {
        std::unique_ptr<IJamTransport> Net = CreateJamTransport();
        SimulatedConnectPlayer Player{120.0};
        std::filesystem::path File;
        std::mutex Mutex;
        std::vector<ConnectNotice> Notices;
        std::shared_ptr<const JamIdentity> Key;
        std::unique_ptr<ConnectClient> Client;

        Device(const std::string& Name, const std::filesystem::path& Dir, std::shared_ptr<const JamIdentity> InKey = nullptr) {
            File = Dir / (Name + "-group.bin");
            Key = InKey ? std::move(InKey) : std::make_shared<const JamIdentity>(*JamIdentity::CreateEphemeral());
            Restart(Name);
        }

        void Restart(const std::string& Name) {
            Client.reset();
            ConnectClientOptions O;
            O.Transport = Net.get();
            O.Player = &Player;
            O.Identity = Key;
            O.GroupFile = File;
            O.DeviceName = Name;
            O.PresenceEvery = 1000ms;
            O.Events.OnNotice = [this](const ConnectNotice& N) {
                std::scoped_lock Lock(Mutex);
                Notices.push_back(N);
            };
            Client = std::make_unique<ConnectClient>(std::move(O));
        }

        ConnectSnapshot Snap() const { return Client->GetSnapshot(); }

        const ConnectDeviceView* Find(const ConnectSnapshot& S, const std::string& Id) const {
            for (const ConnectDeviceView& D : S.Devices) {
                if (D.Id == Id) {
                    return &D;
                }
            }
            return nullptr;
        }
    };

    class ConnectE2E : public ::testing::Test {
    protected:
        void SetUp() override {
            // Skipping here stops the test body; a GTEST_SKIP inside StartServer only left the
            // helper, and the body then ran against no server (PinnedServer... indexed an empty
            // Plan.Servers: an access violation).
            if (std::string Why; !Testing::JamServerProcess::IsAvailable(Why)) {
                GTEST_SKIP() << "Jam server not available: " << Why;
            }
            Dir = Testing::TestTempDir("ytm-connect-e2e-" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + "-" +
                                       ::testing::UnitTest::GetInstance()->current_test_info()->name());
            std::filesystem::create_directories(Dir);
        }
        void TearDown() override {
            if (!Dir.empty()) {
                std::error_code Ignored;
                std::filesystem::remove_all(Dir, Ignored);
            }
        }

        /** Starts the server; a failure here (node and node_modules exist) is a failure, not a skip. */
        [[nodiscard]] bool StartServer(const std::map<std::string, std::string>& Env = {}) {
            std::string Why;
            if (!Server.Start(Env, Why)) {
                ADD_FAILURE() << "the Jam server didn't start: " << Why;
                return false;
            }
            Plan.Servers = {JamServerTarget{.Url = Server.Url(), .Label = "Local", .Trust = {}}};
            return true;
        }

        /** Pairs B into A's group (A makes the group if it has none). Returns false on failure. */
        bool Pair(Device& A, Device& B) {
            A.Client->AddDevice();
            if (!WaitFor([&] { return A.Snap().Pairing.Stage == ConnectPairingStage::CodeShown; })) {
                return false;
            }
            const ConnectSnapshot S = A.Snap();
            EXPECT_NE(S.Pairing.QrText.find("/connect/#pair="), std::string::npos);
            B.Client->JoinWithCode(S.Pairing.Code);
            if (!WaitFor([&] { return A.Snap().Pairing.Stage == ConnectPairingStage::Confirm && B.Snap().Pairing.Stage == ConnectPairingStage::JoinerConfirm; })) {
                return false;
            }
            EXPECT_EQ(A.Snap().Pairing.Sas, B.Snap().Pairing.Sas) << "both screens show the same check code";
            A.Client->ApprovePairing();
            return WaitFor([&] {
                const ConnectSnapshot SA = A.Snap();
                const ConnectSnapshot SB = B.Snap();
                return SB.Pairing.Stage == ConnectPairingStage::Done && SB.Connection == ConnectConnectionState::Connected && SA.Connection == ConnectConnectionState::Connected
                       && A.Find(SA, SB.SelfId) && B.Find(SB, SA.SelfId) && A.Find(SA, SB.SelfId)->bHasPresence && B.Find(SB, SA.SelfId)->bHasPresence;
            });
        }

        std::filesystem::path Dir;
        Testing::JamServerProcess Server;
        JamServerPlan Plan;
    };
} // namespace

TEST_F(ConnectE2E, PairPresenceAndNames) {
    ASSERT_TRUE(StartServer());
    Device A("Desk", Dir);
    Device B("Laptop", Dir);
    A.Client->Start(Plan);
    B.Client->Start(Plan);
    EXPECT_EQ(A.Snap().Connection, ConnectConnectionState::Off) << "no group, nothing sent";
    ASSERT_TRUE(Pair(A, B));
    const ConnectSnapshot SA = A.Snap();
    const ConnectSnapshot SB = B.Snap();
    EXPECT_EQ(A.Find(SA, SB.SelfId)->Name, "Laptop");
    EXPECT_EQ(B.Find(SB, SA.SelfId)->Name, "Desk");
    EXPECT_EQ(SB.ServerUrl, Server.Url()) << "the joiner keeps the server it paired on";
    EXPECT_TRUE(std::filesystem::exists(B.File));
    EXPECT_NE(SA.RemoteUrl.find("/connect/"), std::string::npos);
}

TEST_F(ConnectE2E, TransferHandsOffWithoutSilenceAndRemoteControlWorks) {
    ASSERT_TRUE(StartServer());
    Device A("Desk", Dir);
    Device B("Laptop", Dir);
    A.Client->Start(Plan);
    B.Client->Start(Plan);
    ASSERT_TRUE(Pair(A, B));
    const std::string IdA = A.Snap().SelfId;
    const std::string IdB = B.Snap().SelfId;

    // A starts playing: it claims the authority and B sees it play.
    A.Player.PlayTracks({Song("dQw4w9WgXcQ"), Song("9bZkp7q19f0"), Song("kJQP7kiw5Fk")}, 0, {.Kind = "playlist", .Id = "PL1", .Title = "Mix", .Radio = {}});
    ASSERT_TRUE(WaitFor([&] {
        const ConnectSnapshot S = B.Snap();
        const ConnectDeviceView* D = B.Find(S, IdA);
        return S.ActiveDeviceId == IdA && D && D->State == ConnectPlayState::Playing && D->Now && D->Now->VideoId == "dQw4w9WgXcQ";
    }));
    EXPECT_TRUE(WaitFor([&] { return B.Player.IsRemoteAuthority(); }, 2s)) << "B shows A's playback instead of its own";
    std::this_thread::sleep_for(1500ms);

    // "Play here" on B: A offers, B pre-resolves paused, both switch at one server time.
    B.Client->TransferTo(IdB);
    ASSERT_TRUE(WaitFor([&] { return B.Player.GetLocalState().State == ConnectPlayState::Playing && A.Player.GetStoppedLocalMs() > 0.0; }, 15s));
    const double Gap = B.Player.GetLastStartLocalMs() - A.Player.GetFadeStartLocalMs();
    EXPECT_LT(std::abs(Gap), 120.0) << "the target starts as the sender begins its fade (gap " << Gap << " ms)";
    EXPECT_LT(A.Player.GetStoppedLocalMs() - A.Player.GetFadeStartLocalMs(), 700.0) << "the fade is short";
    const ConnectLocalState LB = B.Player.GetLocalState();
    ASSERT_TRUE(LB.Now);
    EXPECT_EQ(LB.Now->VideoId, "dQw4w9WgXcQ");
    EXPECT_GT(LB.PositionMs, 1400) << "B picked up where A was";
    EXPECT_EQ(LB.QueueLen, 3) << "the queue moved too";
    EXPECT_EQ(B.Player.GetContext().Id, "PL1");
    ASSERT_TRUE(WaitFor([&] { return A.Snap().ActiveDeviceId == IdB && B.Snap().bSelfActive && !A.Snap().bSelfActive; }));
    EXPECT_NE(A.Player.GetLocalState().State, ConnectPlayState::Playing) << "never two devices playing";

    // Remote control from A: pause, seek, volume, next; B (the authority) executes.
    A.Client->SendCommand(IdB, ConnectCommand{.Action = "pause"});
    ASSERT_TRUE(WaitFor([&] { return B.Player.GetLocalState().State == ConnectPlayState::Paused; }));
    A.Client->SendCommand(IdB, ConnectCommand{.Action = "seek", .PosMs = 90'000});
    ASSERT_TRUE(WaitFor([&] { return B.Player.GetLocalState().PositionMs == 90'000; }));
    A.Client->SendCommand(IdB, ConnectCommand{.Action = "volume", .Volume = 35});
    ASSERT_TRUE(WaitFor([&] { return B.Player.GetRequestedVolume() == 35; }));
    A.Client->SendCommand(IdB, ConnectCommand{.Action = "next"});
    ASSERT_TRUE(WaitFor([&] {
        const ConnectLocalState L = B.Player.GetLocalState();
        return L.Now && L.Now->VideoId == "9bZkp7q19f0";
    }));
    // The queue, asked for remotely.
    A.Client->RequestQueue(IdB);
    ASSERT_TRUE(WaitFor([&] { return A.Snap().RemoteQueueFrom == IdB && A.Snap().RemoteQueue.size() == 2; }));
    // A command to a device that isn't the authority is refused there.
    B.Client->SendCommand(IdA, ConnectCommand{.Action = "pause"});
    ASSERT_TRUE(WaitFor([&] {
        std::scoped_lock Lock(B.Mutex);
        for (const ConnectNotice& N : B.Notices) {
            if (N.Text.find("isn't playing") != std::string::npos) return true;
        }
        return false;
    }));

    // Pressing play on A takes the authority back (newest action wins) and B stops.
    A.Player.Play();
    ASSERT_TRUE(WaitFor([&] { return B.Snap().ActiveDeviceId == IdA && B.Player.GetLocalState().State != ConnectPlayState::Playing; }));
}

TEST_F(ConnectE2E, ADeviceStartingWhileAnotherPlaysShowsThatPlayback) {
    ASSERT_TRUE(StartServer());
    Device A("Desk", Dir);
    Device B("Laptop", Dir);
    A.Client->Start(Plan);
    B.Client->Start(Plan);
    ASSERT_TRUE(Pair(A, B));
    const std::string IdA = A.Snap().SelfId;
    A.Player.PlayTracks({Song("dQw4w9WgXcQ")}, 0, {});
    ASSERT_TRUE(WaitFor([&] { return B.Snap().ActiveDeviceId == IdA; }));
    // B quits and starts again (the app restarting): it reconnects from its group file and, with a
    // restored song of its own sitting paused, shows A's live playback instead.
    B.Player.PrepareTransfer({Song("kJQP7kiw5Fk")}, 30'000, false, ConnectRepeat::Off, {}); // "the last song", cued
    B.Player.OnRemoteAuthority(false);
    B.Restart("Laptop");
    B.Client->Start(Plan);
    ASSERT_TRUE(WaitFor([&] {
        const ConnectSnapshot S = B.Snap();
        const ConnectDeviceView* D = B.Find(S, IdA);
        return S.Connection == ConnectConnectionState::Connected && S.ActiveDeviceId == IdA && D && D->Now && D->Now->VideoId == "dQw4w9WgXcQ" && D->PositionMs > 0;
    }));
    EXPECT_TRUE(WaitFor([&] { return B.Player.IsRemoteAuthority(); }, 2s)) << "the engine is told to show the remote device, not the cue";
    EXPECT_NE(B.Player.GetLocalState().State, ConnectPlayState::Playing) << "nothing local started";
    EXPECT_FALSE(B.Snap().bSelfActive);
}

TEST_F(ConnectE2E, RemovingADeviceCutsItOffAndRekeysTheRest) {
    ASSERT_TRUE(StartServer());
    Device A("Desk", Dir);
    Device B("Laptop", Dir);
    Device C("Old phone", Dir);
    A.Client->Start(Plan);
    B.Client->Start(Plan);
    C.Client->Start(Plan);
    ASSERT_TRUE(Pair(A, B));
    ASSERT_TRUE(Pair(A, C));
    const std::string IdC = C.Snap().SelfId;
    A.Client->RemoveDevice(IdC);
    ASSERT_TRUE(WaitFor([&] { return C.Snap().Connection == ConnectConnectionState::Off && !C.Snap().bHasGroup; }));
    EXPECT_FALSE(std::filesystem::exists(C.File)) << "the removed device forgot the group";
    // A and B are together again on the new key, without C.
    ASSERT_TRUE(WaitFor([&] {
        const ConnectSnapshot SA = A.Snap();
        const ConnectSnapshot SB = B.Snap();
        return SA.Connection == ConnectConnectionState::Connected && SB.Connection == ConnectConnectionState::Connected && A.Find(SA, SB.SelfId) && SA.Devices.size() == 2;
    }, 12s));
    EXPECT_NE(A.Snap().SelfId, IdC);
}

TEST_F(ConnectE2E, AWrongCodeFailsAndKeepsTheOldGroup) {
    ASSERT_TRUE(StartServer());
    Device A("Desk", Dir);
    Device B("Laptop", Dir);
    A.Client->Start(Plan);
    B.Client->Start(Plan);
    ASSERT_TRUE(Pair(A, B));
    B.Client->JoinWithCode("ZZZZ-ZZZZ");
    ASSERT_TRUE(WaitFor([&] { return B.Snap().Pairing.Stage == ConnectPairingStage::Failed; }));
    EXPECT_NE(B.Snap().Pairing.Message.find("wrong"), std::string::npos);
    ASSERT_TRUE(WaitFor([&] { return B.Snap().Connection == ConnectConnectionState::Connected; })) << "back in its own group";
    B.Client->JoinWithCode("nope");
    ASSERT_TRUE(WaitFor([&] { return B.Snap().Pairing.Message.find("8 letters") != std::string::npos; }));
}

TEST_F(ConnectE2E, APinnedServerMustProveItsKeyOnTheConnectSocket) {
    // The server's identity key (ADR-0190), made like setup.sh does, in a temp PEM.
    Ed25519::Seed Seed{};
    Seed.fill(7);
    std::vector<std::uint8_t> Der = {0x30, 0x2e, 0x02, 0x01, 0x00, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x70, 0x04, 0x22, 0x04, 0x20};
    Der.insert(Der.end(), Seed.begin(), Seed.end());
    static constexpr char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string Pem;
    for (std::size_t I = 0; I < Der.size(); I += 3) {
        const std::uint32_t V = (std::uint32_t{Der[I]} << 16) | (I + 1 < Der.size() ? std::uint32_t{Der[I + 1]} << 8 : 0u) | (I + 2 < Der.size() ? Der[I + 2] : 0u);
        Pem += B64[(V >> 18) & 63];
        Pem += B64[(V >> 12) & 63];
        Pem += I + 1 < Der.size() ? B64[(V >> 6) & 63] : '=';
        Pem += I + 2 < Der.size() ? B64[V & 63] : '=';
    }
    const std::filesystem::path KeyFile = Dir / "server-key.pem";
    std::ofstream(KeyFile, std::ios::binary) << "-----BEGIN PRIVATE KEY-----\n" << Pem << "\n-----END PRIVATE KEY-----\n";
    ASSERT_TRUE(StartServer({{"JAM_SERVER_KEY_FILE", KeyFile.string()}, {"JAM_SERVER_ID", "test-1"}}));
    const std::string Pub = Base64UrlEncode(Ed25519::DerivePublicKey(Seed));
    Plan.Servers[0].Trust = {.ServerId = "test-1", .PinnedKeys = {Pub}, .bRequireChannelBinding = false};
    Device A("Desk", Dir);
    Device B("Laptop", Dir);
    A.Client->Start(Plan);
    B.Client->Start(Plan);
    ASSERT_TRUE(Pair(A, B));
    EXPECT_EQ(A.Snap().ServerTrust, JamServerTrustState::Verified);
    // The wrong pin: refused before hello, so the group token never reaches it.
    Ed25519::Seed Other{};
    Other.fill(8);
    Plan.Servers[0].Trust.PinnedKeys = {Base64UrlEncode(Ed25519::DerivePublicKey(Other))};
    Device C("Impostor test", Dir);
    C.Client->Start(Plan);
    C.Client->JoinWithCode("ABCD-1234");
    ASSERT_TRUE(WaitFor([&] { return C.Snap().Pairing.Stage == ConnectPairingStage::Failed; }));
    EXPECT_NE(C.Snap().Pairing.Message.find("verify"), std::string::npos);
}
