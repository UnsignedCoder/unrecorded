// Jam client integration tests (10.6, 10.8.3): real C++ clients against the real Node server
// (server/jam, started on an ephemeral port), no mocks. Label "jam": excluded from the fast
// preset, run with `ctest --preset win-debug-jam`. Skipped when node or server/jam/node_modules
// is missing.

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

#include "engine/Public/Jam/JamClient.h"
#include "engine/Public/Crypto/Ed25519.h"
#include "engine/Public/Jam/JamIdentity.h"
#include "engine/Public/Jam/JamServerAuth.h"
#include "engine/Public/Jam/JamTransport.h"
#include "engine/Public/Jam/SimulatedJamPlayer.h"
#include "tests/engine/Jam/JamServerProcess.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    double NowMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

    /** Polls Condition every 20 ms for up to Timeout. */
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

    /** An unpinned server (TLS only, as before ADR-0190). */
    JamServerTarget Open(const std::string& Url) { return {.Url = Url, .Label = Url, .Trust = {}}; }

    /** A server whose identity key must be Key (ADR-0190); loopback, so no TLS binding. */
    JamServerTarget PinnedTo(const std::string& Url, const std::string& Key, const std::string& ServerId = "test-1") {
        return {.Url = Url, .Label = "Test server", .Trust = {.ServerId = ServerId, .PinnedKeys = {Key}, .bRequireChannelBinding = false}};
    }

    std::string StdBase64(const std::vector<std::uint8_t>& Bytes) {
        static constexpr char Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string Out;
        for (std::size_t I = 0; I < Bytes.size(); I += 3) {
            const std::uint32_t V = (std::uint32_t{Bytes[I]} << 16) | (I + 1 < Bytes.size() ? std::uint32_t{Bytes[I + 1]} << 8 : 0u) | (I + 2 < Bytes.size() ? Bytes[I + 2] : 0u);
            Out += Alphabet[(V >> 18) & 63];
            Out += Alphabet[(V >> 12) & 63];
            Out += I + 1 < Bytes.size() ? Alphabet[(V >> 6) & 63] : '=';
            Out += I + 2 < Bytes.size() ? Alphabet[V & 63] : '=';
        }
        return Out;
    }

    /** A server identity key as the server's setup makes it (PKCS#8 PEM), in a temp file; returns the public key. */
    struct ServerKeyFile {
        std::filesystem::path Path;
        std::string PublicKey;

        explicit ServerKeyFile(const std::uint8_t Fill) {
            Ed25519::Seed Seed{};
            Seed.fill(Fill);
            std::vector<std::uint8_t> Der = {0x30, 0x2e, 0x02, 0x01, 0x00, 0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, 0x70, 0x04, 0x22, 0x04, 0x20};
            Der.insert(Der.end(), Seed.begin(), Seed.end());
            PublicKey = Base64UrlEncode(Ed25519::DerivePublicKey(Seed));
            Path = Testing::TestTempDir("ytm-jam-server-key-" + std::to_string(Fill) + "-" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + ".pem");
            std::ofstream(Path, std::ios::binary) << "-----BEGIN PRIVATE KEY-----\n" << StdBase64(Der) << "\n-----END PRIVATE KEY-----\n";
        }
        ~ServerKeyFile() {
            std::error_code Ignored;
            std::filesystem::remove(Path, Ignored);
        }
        ServerKeyFile(const ServerKeyFile&) = delete;
        ServerKeyFile& operator=(const ServerKeyFile&) = delete;
    };

    /**
     * REST to one server, sockets to another: an impostor that relays the REST pre-flight to the
     * real server but serves the socket itself.
     */
    class SplitTransport final : public IJamTransport {
    public:
        SplitTransport(std::string InFrom, std::string InTo) : From(std::move(InFrom)), To(std::move(InTo)) {}
        Result<JamHttpResponse> Request(const std::string_view Method, const std::string& Url, const std::string& Body, const std::chrono::milliseconds Timeout) override {
            return Real->Request(Method, Url, Body, Timeout);
        }
        Result<std::unique_ptr<IJamWebSocket>> Connect(const std::string& Url, const std::chrono::milliseconds Timeout) override {
            std::string Swapped = Url;
            if (const std::size_t At = Swapped.find(From); At != std::string::npos) {
                Swapped.replace(At, From.size(), To);
            }
            return Real->Connect(Swapped, Timeout);
        }

    private:
        std::unique_ptr<IJamTransport> Real = CreateJamTransport();
        std::string From;
        std::string To;
    };

    JamTrack MakeTrack(const std::string& Video, std::int64_t DurationMs, const std::string& Title = "Track") {
        JamTrack T;
        T.VideoId = Video;
        T.Title = Title;
        T.Artist = "Artist";
        T.DurationMs = DurationMs;
        return T;
    }

    /** One headless participant: transport, key, simulated player, client, collected events. */
    struct Participant {
        std::unique_ptr<IJamTransport> Net;
        SimulatedJamPlayer Player;
        std::mutex Mutex;
        std::vector<JamChatMessage> Chats;
        std::vector<JamReaction> Reactions;
        std::vector<JamNotice> Notices;
        std::unique_ptr<JamClient> Client;

        explicit Participant(const std::string& Name, std::unique_ptr<IJamTransport> InNet = nullptr) : Net(InNet ? std::move(InNet) : CreateJamTransport()) {
            JamClientOptions O;
            O.Transport = Net.get();
            O.Player = &Player;
            O.Identity = std::make_shared<const JamIdentity>(*JamIdentity::CreateEphemeral());
            O.Profile.DisplayName = Name;
            O.Profile.AvatarUrl = "https://yt3.ggpht.com/a/avatar=s88";
            O.Events.OnChat = [this](const JamChatMessage& M) {
                std::scoped_lock Lock(Mutex);
                Chats.push_back(M);
            };
            O.Events.OnReactions = [this](const std::vector<JamReaction>& R) {
                std::scoped_lock Lock(Mutex);
                Reactions.insert(Reactions.end(), R.begin(), R.end());
            };
            O.Events.OnNotice = [this](const JamNotice& N) {
                std::scoped_lock Lock(Mutex);
                Notices.push_back(N);
            };
            Client = std::make_unique<JamClient>(std::move(O));
        }

        JamClientSnapshot Snap() const { return Client->GetSnapshot(); }
        bool Connected() const { return Snap().Connection == JamConnectionState::Connected && Snap().bHasRoom; }
        bool HasNotice(JamNotice::Kind Kind) {
            std::scoped_lock Lock(Mutex);
            return std::any_of(Notices.begin(), Notices.end(), [&](const JamNotice& N) { return N.Type == Kind; });
        }
    };

    class JamIntegration : public ::testing::Test {
    protected:
        void SetUp() override {
            // Here a skip stops the test body; the one in StartServer needs IsSkipped() after it.
            if (std::string Why; !Testing::JamServerProcess::IsAvailable(Why)) {
                GTEST_SKIP() << "Jam server not available: " << Why;
            }
        }

        void StartServer(const std::map<std::string, std::string>& Env = {}) {
            std::string Why;
            if (!Server.Start(Env, Why)) {
                GTEST_SKIP() << "Jam server not available: " << Why;
            }
        }

        /** Host creates; guests join with the link; everyone connected. */
        std::vector<std::unique_ptr<Participant>> Room(const int Guests) {
            std::vector<std::unique_ptr<Participant>> P;
            P.push_back(std::make_unique<Participant>("Host"));
            P[0]->Client->Create(Server.Url(), "Test room");
            EXPECT_TRUE(WaitFor([&] { return P[0]->Connected() && !P[0]->Snap().ShareLink.empty(); }));
            const std::string Link = P[0]->Snap().ShareLink;
            for (int I = 0; I < Guests; ++I) {
                P.push_back(std::make_unique<Participant>("Guest " + std::to_string(I + 1)));
                P.back()->Client->Join(Server.Url(), Link);
            }
            for (auto& One : P) {
                EXPECT_TRUE(WaitFor([&] { return One->Connected(); })) << One->Snap().EndReason;
            }
            EXPECT_TRUE(WaitFor([&] { return P[0]->Snap().Room.Participants.size() == P.size(); }));
            return P;
        }

        /** |a - b| of the two simulated players, read at the same instant (same process clock). */
        static double Spread(Participant& A, Participant& B) {
            return std::abs(static_cast<double>(A.Player.GetLocalState().PositionMs - B.Player.GetLocalState().PositionMs));
        }

        Testing::JamServerProcess Server;
    };
} // namespace

TEST_F(JamIntegration, CreateJoinChatReactionsAndRoles) {
    StartServer();
    if (IsSkipped()) {
        return;
    }
    auto P = Room(1);
    Participant& Host = *P[0];
    Participant& Guest = *P[1];
    EXPECT_TRUE(Host.Snap().bIsHost);
    EXPECT_FALSE(Guest.Snap().bIsHost);
    EXPECT_EQ(Guest.Snap().Room.HostId, Host.Snap().SelfId);
    EXPECT_TRUE(Guest.Snap().ShareLink.starts_with("unrecorded://jam/"));

    Guest.Client->SendChat("hello <b>there</b>");
    ASSERT_TRUE(WaitFor([&] {
        std::scoped_lock Lock(Host.Mutex);
        return !Host.Chats.empty();
    }));
    {
        std::scoped_lock Lock(Host.Mutex);
        EXPECT_EQ(Host.Chats[0].Text, "hello <b>there</b>"); // plain text, carried verbatim; the UI never renders it as markup
        EXPECT_EQ(Host.Chats[0].DisplayName, "Guest 1");
    }
    Host.Client->React(JamReactionEmoji()[0]);
    Host.Client->React(JamReactionEmoji()[0]);
    ASSERT_TRUE(WaitFor([&] {
        std::scoped_lock Lock(Guest.Mutex);
        return !Guest.Reactions.empty();
    }));

    // Guests can't use host commands: refused locally with a notice.
    Guest.Client->Skip();
    EXPECT_TRUE(WaitFor([&] { return Guest.HasNotice(JamNotice::Kind::Error); }));

    // Client-side chat bucket (5 burst / 1 per s).
    for (int I = 0; I < 8; ++I) {
        Guest.Client->SendChat("spam " + std::to_string(I));
    }
    EXPECT_TRUE(WaitFor([&] { return Guest.HasNotice(JamNotice::Kind::RateLimited); }));

    Guest.Client->Leave();
    EXPECT_TRUE(WaitFor([&] { return Host.Snap().Room.Participants.size() == 1; }));
    EXPECT_EQ(Guest.Snap().Connection, JamConnectionState::Ended);
}

TEST_F(JamIntegration, ThreeClientsPlayInSyncThroughATransition) {
    StartServer({{"JAM_TRANSITION_LEAD_MS", "750"}});
    if (IsSkipped()) {
        return;
    }
    auto P = Room(2);
    Participant& Host = *P[0];
    // Sound cards that run fast and slow: the guests' drift controllers must absorb it.
    P[1]->Player.SetClockSkewPpm(+3000);
    P[2]->Player.SetClockSkewPpm(-3000);
    P[1]->Player.SetLoadLatencyMs(180);
    P[2]->Player.SetLoadLatencyMs(40);

    Host.Client->AddToQueue(MakeTrack("aaaaaaaaaaa", 9000, "First"));
    Host.Client->AddToQueue(MakeTrack("bbbbbbbbbbb", 60'000, "Second"));
    // The host auto-plays an idle room with a queue.
    ASSERT_TRUE(WaitFor([&] {
        for (auto& One : P) {
            if (One->Player.GetLocalState().State != PlayerState::Playing) {
                return false;
            }
        }
        return true;
    }));
    std::this_thread::sleep_for(3s);
    double Worst = 0;
    for (int I = 0; I < 20; ++I) {
        Worst = std::max({Worst, Spread(Host, *P[1]), Spread(Host, *P[2])});
        std::this_thread::sleep_for(100ms);
    }
    EXPECT_LT(Worst, 80.0) << "spread during the first track";

    // The host asks for the skip a lead before the end; all three move to the second track.
    ASSERT_TRUE(WaitFor([&] {
        for (auto& One : P) {
            if (One->Player.GetLocalState().VideoId != "bbbbbbbbbbb" || One->Player.GetLocalState().State != PlayerState::Playing) {
                return false;
            }
        }
        return true;
    }, 12s));
    std::this_thread::sleep_for(3s);
    Worst = 0;
    for (int I = 0; I < 20; ++I) {
        Worst = std::max({Worst, Spread(Host, *P[1]), Spread(Host, *P[2])});
        std::this_thread::sleep_for(100ms);
    }
    EXPECT_LT(Worst, 80.0) << "spread after the transition";
    std::printf("[jam] three clients, +-3000 ppm skew: worst spread %.1f ms after the transition\n", Worst);
}

TEST_F(JamIntegration, HostPauseSeekAndLateJoinerSnapshot) {
    StartServer();
    if (IsSkipped()) {
        return;
    }
    auto P = Room(1);
    Participant& Host = *P[0];
    Participant& Guest = *P[1];
    Host.Client->AddToQueue(MakeTrack("aaaaaaaaaaa", 120'000));
    ASSERT_TRUE(WaitFor([&] { return Guest.Player.GetLocalState().State == PlayerState::Playing; }));
    std::this_thread::sleep_for(1500ms);
    Host.Client->Pause();
    ASSERT_TRUE(WaitFor([&] { return Guest.Player.GetLocalState().State == PlayerState::Paused && Host.Player.GetLocalState().State == PlayerState::Paused; }));
    EXPECT_LT(Spread(Host, Guest), 80.0);
    Host.Client->Seek(60'000);
    ASSERT_TRUE(WaitFor([&] { return std::abs(Guest.Player.GetLocalState().PositionMs - 60'000) < 100; }));
    Host.Client->Play();
    ASSERT_TRUE(WaitFor([&] { return Guest.Player.GetLocalState().State == PlayerState::Playing; }));
    std::this_thread::sleep_for(2s);
    EXPECT_LT(Spread(Host, Guest), 80.0);

    // A late joiner gets the snapshot (FR-11) and lands in sync.
    const double Before = NowMs();
    Participant Late("Late");
    Late.Client->Join(Server.Url(), Host.Snap().ShareLink);
    ASSERT_TRUE(WaitFor([&] { return Late.Connected(); }));
    EXPECT_LT(NowMs() - Before, 3000.0);
    ASSERT_TRUE(WaitFor([&] { return Late.Player.GetLocalState().State == PlayerState::Playing; }));
    std::this_thread::sleep_for(3s);
    EXPECT_LT(Spread(Host, Late), 80.0);
}

TEST_F(JamIntegration, KickRotateAndTransferHost) {
    StartServer();
    if (IsSkipped()) {
        return;
    }
    auto P = Room(2);
    Participant& Host = *P[0];
    const std::string OldLink = Host.Snap().ShareLink;
    const std::string Kicked = P[1]->Snap().SelfId;
    Host.Client->Kick(Kicked);
    ASSERT_TRUE(WaitFor([&] { return P[1]->Snap().Connection == JamConnectionState::Ended; }));
    EXPECT_NE(P[1]->Snap().EndReason.find("removed"), std::string::npos);
    EXPECT_TRUE(WaitFor([&] { return Host.Snap().Room.Participants.size() == 2; }));

    Host.Client->RotateJoinLink();
    ASSERT_TRUE(WaitFor([&] { return Host.Snap().ShareLink != OldLink; }));
    Participant Stranger("Stranger");
    Stranger.Client->Join(Server.Url(), OldLink);
    ASSERT_TRUE(WaitFor([&] { return Stranger.Snap().Connection == JamConnectionState::Ended; }));

    // Transfer the seat to the remaining guest.
    Host.Client->TransferHost(P[2]->Snap().SelfId);
    ASSERT_TRUE(WaitFor([&] { return P[2]->Snap().bIsHost && !Host.Snap().bIsHost; }));
    EXPECT_TRUE(WaitFor([&] { return P[2]->HasNotice(JamNotice::Kind::HostGranted); }));
}

TEST_F(JamIntegration, ChaosHostCrashFailsOverAndPlaybackContinues) {
    StartServer({{"JAM_FAILOVER_GRACE_MS", "1500"}});
    if (IsSkipped()) {
        return;
    }
    auto P = Room(2);
    Participant& Host = *P[0];
    Host.Client->AddToQueue(MakeTrack("aaaaaaaaaaa", 120'000));
    ASSERT_TRUE(WaitFor([&] { return P[1]->Player.GetLocalState().State == PlayerState::Playing && P[2]->Player.GetLocalState().State == PlayerState::Playing; }));
    std::this_thread::sleep_for(1s);

    const double Crash = NowMs();
    Host.Client->CrashForTest(); // like killing the process: no leave, the socket just dies
    ASSERT_TRUE(WaitFor([&] { return P[1]->Snap().bIsHost || P[2]->Snap().bIsHost; }, 10s));
    const double FailoverMs = NowMs() - Crash;
    Participant& NewHost = P[1]->Snap().bIsHost ? *P[1] : *P[2];
    Participant& Other = P[1]->Snap().bIsHost ? *P[2] : *P[1];
    EXPECT_EQ(&NewHost, P[1].get()) << "the earliest joiner takes over";
    EXPECT_TRUE(WaitFor([&] { return NewHost.HasNotice(JamNotice::Kind::HostGranted); })); // private host_granted follows host_changed
    // Failover = the 1.5 s grace plus detection; the M10 target is under 2 s past the grace.
    EXPECT_LT(FailoverMs - 1500.0, 2000.0);
    std::printf("[jam] host crash: new host after %.0f ms (grace 1500)\n", FailoverMs);
    // Nobody stopped playing, and they stay together under the new host's pulse.
    EXPECT_EQ(Other.Player.GetLocalState().State, PlayerState::Playing);
    std::this_thread::sleep_for(3s);
    EXPECT_LT(Spread(NewHost, Other), 80.0);
    // The new host can drive.
    NewHost.Client->Pause();
    EXPECT_TRUE(WaitFor([&] { return Other.Player.GetLocalState().State == PlayerState::Paused; }));
}

TEST_F(JamIntegration, ChaosTwoSecondDropAtATransitionRecovers) {
    StartServer();
    if (IsSkipped()) {
        return;
    }
    auto P = Room(1);
    Participant& Host = *P[0];
    Participant& Guest = *P[1];
    Host.Client->AddToQueue(MakeTrack("aaaaaaaaaaa", 5000));
    Host.Client->AddToQueue(MakeTrack("bbbbbbbbbbb", 60'000));
    ASSERT_TRUE(WaitFor([&] { return Guest.Player.GetLocalState().State == PlayerState::Playing; }));
    // Drop the guest's network for 2 s just before the transition (about 1 s before the end).
    ASSERT_TRUE(WaitFor([&] { return Guest.Player.GetLocalState().PositionMs > 3500; }, 10s));
    Guest.Client->DropConnectionForTest(2s);
    ASSERT_TRUE(WaitFor([&] { return Guest.Snap().Connection == JamConnectionState::Reconnecting; }, 3s));
    EXPECT_TRUE(Guest.Snap().bResyncing);
    // Open loop: still playing on the local clock.
    EXPECT_NE(Guest.Player.GetLocalState().State, PlayerState::Idle);
    // Back: the reconnect snapshot carries the new track; the guest catches up.
    ASSERT_TRUE(WaitFor([&] { return Guest.Connected(); }, 10s));
    ASSERT_TRUE(WaitFor([&] { return Guest.Player.GetLocalState().VideoId == "bbbbbbbbbbb" && Guest.Player.GetLocalState().State == PlayerState::Playing; }));
    EXPECT_TRUE(WaitFor([&] { return Spread(Host, Guest) < 80.0; }, 6s));
    EXPECT_FALSE(Guest.Snap().bResyncing);
    EXPECT_TRUE(Guest.HasNotice(JamNotice::Kind::Info)); // "Reconnected"
}

TEST_F(JamIntegration, ChaosServerFreezeIsDetectedAndRecovered) {
    StartServer();
    if (IsSkipped()) {
        return;
    }
    auto P = Room(1);
    Participant& Guest = *P[1];
    P[0]->Client->AddToQueue(MakeTrack("aaaaaaaaaaa", 120'000));
    ASSERT_TRUE(WaitFor([&] { return Guest.Player.GetLocalState().State == PlayerState::Playing; }));
    Server.Suspend();
    std::this_thread::sleep_for(2s);
    // Two seconds of silence: still playing (open loop), not yet declared dead.
    EXPECT_EQ(Guest.Player.GetLocalState().State, PlayerState::Playing);
    Server.Resume();
    // Recovery takes as long as it takes on a loaded machine: poll for it (bounded) instead of
    // asserting after a fixed sleep.
    EXPECT_TRUE(WaitFor([&] { return Guest.Connected(); }, 10s)) << Guest.Snap().EndReason;
    EXPECT_TRUE(WaitFor([&] { return Spread(*P[0], Guest) < 80.0; }, 6s)) << "spread " << Spread(*P[0], Guest);
}

TEST_F(JamIntegration, RegionBlockedTrackIsMutedLocallyOnly) {
    StartServer();
    if (IsSkipped()) {
        return;
    }
    auto P = Room(1);
    P[1]->Player.MarkUnavailable("blockedvid1");
    P[0]->Client->AddToQueue(MakeTrack("blockedvid1", 4000));
    P[0]->Client->AddToQueue(MakeTrack("aaaaaaaaaaa", 60'000));
    ASSERT_TRUE(WaitFor([&] { return P[1]->Snap().Sync.bUnavailableHere; }));
    EXPECT_TRUE(WaitFor([&] { return P[0]->Player.GetLocalState().State == PlayerState::Playing; })); // the host plays it (after the scheduled start)
    ASSERT_TRUE(WaitFor([&] { return P[1]->Player.GetLocalState().VideoId == "aaaaaaaaaaa" && P[1]->Player.GetLocalState().State == PlayerState::Playing; }, 10s));
    std::this_thread::sleep_for(2s);
    EXPECT_LT(Spread(*P[0], *P[1]), 80.0);
}

TEST_F(JamIntegration, HostStaysConnectedWhileOnlySendingPulses) {
    // Regression (found with ytm-cli jam-client): the server never echoes a host's own pulses,
    // so a host that only sends must still keep the socket alive with pings.
    StartServer();
    if (IsSkipped()) {
        return;
    }
    auto P = Room(1);
    P[0]->Client->AddToQueue(MakeTrack("aaaaaaaaaaa", 120'000));
    ASSERT_TRUE(WaitFor([&] { return P[0]->Player.GetLocalState().State == PlayerState::Playing; }));
    std::this_thread::sleep_for(15s);
    EXPECT_TRUE(P[0]->Connected());
    EXPECT_FALSE(P[0]->HasNotice(JamNotice::Kind::Info)) << "the host reconnected: its socket was declared dead";
}

// ADR-0186: share links carry no server, so a join asks each candidate until one knows the token,
// and "auto" measures /meta on each and creates on the faster one.
TEST_F(JamIntegration, JoinFindsTheRoomOnTheSecondServerAndAutoCreates) {
    StartServer();
    if (IsSkipped()) {
        return;
    }
    Testing::JamServerProcess Other;
    if (std::string Why; !Other.Start({}, Why)) {
        GTEST_SKIP() << "second Jam server not available: " << Why;
    }
    Participant Host("Host");
    Host.Client->Create(Other.Url(), "On the second server");
    ASSERT_TRUE(WaitFor([&] { return Host.Connected() && !Host.Snap().ShareLink.empty(); }));

    Participant Guest("Guest");
    Guest.Client->Join(JamServerPlan{.Servers = {Open(Server.Url()), Open(Other.Url())}}, Host.Snap().ShareLink);
    ASSERT_TRUE(WaitFor([&] { return Guest.Connected(); })) << Guest.Snap().EndReason;
    EXPECT_EQ(Guest.Snap().ServerUrl, Other.Url());
    EXPECT_EQ(Guest.Snap().Room.SessionId, Host.Snap().Room.SessionId);

    Participant Lost("Lost");
    Lost.Client->Join(JamServerPlan{.Servers = {Open(Server.Url())}}, Host.Snap().ShareLink);
    ASSERT_TRUE(WaitFor([&] { return Lost.Snap().Connection == JamConnectionState::Ended; }));
    EXPECT_NE(Lost.Snap().EndReason.find("ended"), std::string::npos) << Lost.Snap().EndReason;

    Participant Auto("Auto");
    Auto.Client->Create(JamServerPlan{.Servers = {Open(Server.Url()), Open(Other.Url())}, .bByLatency = true}, "Auto");
    ASSERT_TRUE(WaitFor([&] { return Auto.Connected(); })) << Auto.Snap().EndReason;
    EXPECT_TRUE(Auto.Snap().ServerUrl == Server.Url() || Auto.Snap().ServerUrl == Other.Url());
}

// ADR-0190: a server with an identity key proves it (REST pre-flight and socket) before the
// client sends anything personal; a wrong key, a server without a key and a socket redirected to
// an impostor are all refused with the same message, and nothing is sent.
TEST_F(JamIntegration, PinnedServerProvesItsKeyBeforeHello) {
    ServerKeyFile Key(0x21);
    StartServer({{"JAM_SERVER_KEY_FILE", Key.Path.string()}, {"JAM_SERVER_ID", "test-1"}});
    if (IsSkipped()) {
        return;
    }
    Participant Host("Host");
    Host.Client->Create(JamServerPlan{.Servers = {PinnedTo(Server.Url(), Key.PublicKey)}}, "Verified room");
    ASSERT_TRUE(WaitFor([&] { return Host.Connected() && !Host.Snap().ShareLink.empty(); })) << Host.Snap().EndReason;
    EXPECT_EQ(Host.Snap().ServerTrust, JamServerTrustState::Verified);
    EXPECT_EQ(Host.Snap().ServerKeyFingerprint, JamServerAuth::Fingerprint(Key.PublicKey));
    EXPECT_FALSE(Host.Snap().bServerChannelBound); // plain ws on loopback: nothing to bind to
    EXPECT_EQ(Host.Snap().ServerLabel, "Test server");

    Participant Guest("Guest");
    Guest.Client->Join(JamServerPlan{.Servers = {PinnedTo(Server.Url(), Key.PublicKey)}}, Host.Snap().ShareLink);
    ASSERT_TRUE(WaitFor([&] { return Guest.Connected(); })) << Guest.Snap().EndReason;
    EXPECT_EQ(Guest.Snap().ServerTrust, JamServerTrustState::Verified);
    ASSERT_TRUE(WaitFor([&] { return Host.Snap().Room.Participants.size() == 2; }));

    // A reconnect proves the key again on the new socket.
    Guest.Client->DropConnectionForTest();
    ASSERT_TRUE(WaitFor([&] { return Guest.HasNotice(JamNotice::Kind::Info) && Guest.Connected(); })) << Guest.Snap().EndReason;
    EXPECT_EQ(Guest.Snap().ServerTrust, JamServerTrustState::Verified);

    // An old-style client (no pin) still joins the same server.
    Participant Old("Old build");
    Old.Client->Join(Server.Url(), Host.Snap().ShareLink);
    ASSERT_TRUE(WaitFor([&] { return Old.Connected(); })) << Old.Snap().EndReason;
    EXPECT_EQ(Old.Snap().ServerTrust, JamServerTrustState::Unverified);
}

TEST_F(JamIntegration, WrongKeyOrUnsignedServerIsRefusedAndNothingIsSent) {
    ServerKeyFile Key(0x22);
    ServerKeyFile Wrong(0x23);
    StartServer({{"JAM_SERVER_KEY_FILE", Key.Path.string()}, {"JAM_SERVER_ID", "test-1"}});
    if (IsSkipped()) {
        return;
    }
    Participant Host("Host");
    Host.Client->Create(Server.Url(), "Room");
    ASSERT_TRUE(WaitFor([&] { return Host.Connected() && !Host.Snap().ShareLink.empty(); }));
    const std::string Link = Host.Snap().ShareLink;

    // Wrong pinned key: refused at the REST pre-flight, before the join token is sent.
    Participant A("Should not appear");
    A.Client->Join(JamServerPlan{.Servers = {PinnedTo(Server.Url(), Wrong.PublicKey)}}, Link);
    ASSERT_TRUE(WaitFor([&] { return A.Snap().Connection == JamConnectionState::Ended; }));
    EXPECT_EQ(A.Snap().EndReason, JamServerAuth::FailureText);
    // The right key under another server id is refused too.
    Participant B("Should not appear");
    B.Client->Create(JamServerPlan{.Servers = {PinnedTo(Server.Url(), Key.PublicKey, "eu-1")}}, "Nope");
    ASSERT_TRUE(WaitFor([&] { return B.Snap().Connection == JamConnectionState::Ended; }));
    EXPECT_EQ(B.Snap().EndReason, JamServerAuth::FailureText);

    // A server without any key (like one from before ADR-0190), for a client that pinned one.
    Testing::JamServerProcess Unsigned;
    if (std::string Why; !Unsigned.Start({}, Why)) {
        GTEST_SKIP() << "second Jam server not available: " << Why;
    }
    Participant C("Should not appear");
    C.Client->Create(JamServerPlan{.Servers = {PinnedTo(Unsigned.Url(), Key.PublicKey)}}, "Nope");
    ASSERT_TRUE(WaitFor([&] { return C.Snap().Connection == JamConnectionState::Ended; }));
    EXPECT_EQ(C.Snap().EndReason, JamServerAuth::FailureText);

    // Auto-style plan: the impostor fails, the next server takes the room (nothing went to the first).
    Participant D("Falls through");
    D.Client->Create(JamServerPlan{.Servers = {PinnedTo(Unsigned.Url(), Key.PublicKey), PinnedTo(Server.Url(), Key.PublicKey)}}, "Second");
    ASSERT_TRUE(WaitFor([&] { return D.Connected(); })) << D.Snap().EndReason;
    EXPECT_EQ(D.Snap().ServerUrl, Server.Url());

    // Only Host, the unpinned room, and D's room exist; nobody refused ever reached a room.
    std::this_thread::sleep_for(300ms);
    EXPECT_EQ(Host.Snap().Room.Participants.size(), 1u);
}

TEST_F(JamIntegration, SocketRedirectedToAnImpostorIsRefusedBeforeHello) {
    ServerKeyFile Key(0x24);
    ServerKeyFile ImpostorKey(0x25);
    StartServer({{"JAM_SERVER_KEY_FILE", Key.Path.string()}, {"JAM_SERVER_ID", "test-1"}});
    if (IsSkipped()) {
        return;
    }
    Participant Host("Host");
    Host.Client->Create(JamServerPlan{.Servers = {PinnedTo(Server.Url(), Key.PublicKey)}}, "Room");
    ASSERT_TRUE(WaitFor([&] { return Host.Connected() && !Host.Snap().ShareLink.empty(); }));

    for (const bool bImpostorHasKey : {false, true}) {
        Testing::JamServerProcess Impostor;
        std::map<std::string, std::string> Env;
        if (bImpostorHasKey) {
            Env = {{"JAM_SERVER_KEY_FILE", ImpostorKey.Path.string()}, {"JAM_SERVER_ID", "test-1"}};
        }
        if (std::string Why; !Impostor.Start(Env, Why)) {
            GTEST_SKIP() << "second Jam server not available: " << Why;
        }
        // The REST pre-flight and ResolveJoin reach the real server; the socket reaches the impostor.
        const auto Port = [](const std::string& Url) { return Url.substr(Url.rfind(':')); };
        Participant Guest("Should not appear", std::make_unique<SplitTransport>(Port(Server.Url()), Port(Impostor.Url())));
        Guest.Client->Join(JamServerPlan{.Servers = {PinnedTo(Server.Url(), Key.PublicKey)}}, Host.Snap().ShareLink);
        ASSERT_TRUE(WaitFor([&] { return Guest.Snap().Connection == JamConnectionState::Ended; })) << (bImpostorHasKey ? "keyed impostor" : "keyless impostor");
        EXPECT_EQ(Guest.Snap().EndReason, JamServerAuth::FailureText);
        EXPECT_FALSE(Guest.Snap().bHasRoom);
    }
    EXPECT_EQ(Host.Snap().Room.Participants.size(), 1u);
}
