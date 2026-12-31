// Jam/Connect transport conformance (ROADMAP 14.1.7, ADR-0275): the same tests against every
// IJamTransport this platform builds. On Windows that is WinHTTP (the app's) and the curl
// WebSocket transport (Android's, built here for these tests). The server is
// ws-conformance-server.mjs: Node built-ins only, 127.0.0.1 only, its own CA and leaf
// certificate made per run. Nothing here reaches any other host. Skipped when node is missing.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/Public/Jam/CurlJamTransport.h"
#include "engine/Public/Jam/JamTransport.h"
#include "tests/engine/Jam/NodeScriptProcess.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    /** The running test server (one per test suite run). */
    struct ServerInfo {
        Testing::NodeScriptProcess Process;
        int Port = 0;
        int TlsPort = 0;
        std::string CaPem;
        std::string LeafSha256;
        std::string CaSha256;
    };

    /** Started once in SetUpTestSuite. */
    std::unique_ptr<ServerInfo> GServer;
    /** Why it didn't start, if it didn't. */
    std::string GServerWhy;

    constexpr std::size_t MaxFrame = 256 * 1024;

    /** @brief An environment variable's value, or empty when unset (no CRT deprecation warning on MSVC). */
    std::string ReadEnv(const char* Name) {
#if defined(_WIN32)
        char* Value = nullptr;
        std::size_t Length = 0;
        if (_dupenv_s(&Value, &Length, Name) != 0 || !Value) {
            return {};
        }
        std::string Out(Value);
        std::free(Value);
        return Out;
#else
        const char* Value = std::getenv(Name);
        return Value ? std::string(Value) : std::string();
#endif
    }

    class JamTransportConformance : public ::testing::TestWithParam<std::string> {
    protected:
        static void SetUpTestSuite() {
            if (GServer || !GServerWhy.empty()) {
                return;
            }
            auto Server = std::make_unique<ServerInfo>();
            std::string Line;
            // A server someone else started: the emulator run (14.1.9) starts it on the host and
            // forwards its ports with adb reverse (tools/android/jam-conformance.ps1), then names a
            // file holding its first line here. Otherwise this process starts it.
            if (const std::string Started = ReadEnv("YTM_JAM_CONFORMANCE_SERVER"); !Started.empty()) {
                std::ifstream In(Started, std::ios::binary);
                if (!std::getline(In, Line)) {
                    GServerWhy = "YTM_JAM_CONFORMANCE_SERVER names no readable file: " + Started;
                    return;
                }
            } else {
                if (!Testing::NodeScriptProcess::IsAvailable(GServerWhy)) {
                    return;
                }
                if (!Server->Process.Start(std::filesystem::path(YTM_TEST_SOURCE_DIR) / "engine" / "Jam" / "ws-conformance-server.mjs", Line, GServerWhy)) {
                    return;
                }
            }
            const nlohmann::json J = nlohmann::json::parse(Line, nullptr, false);
            if (!J.is_object() || J.value("event", "") != "listening") {
                GServerWhy = "unexpected first line: " + Line.substr(0, 200);
                return;
            }
            Server->Port = J["port"].get<int>();
            Server->TlsPort = J["tlsPort"].get<int>();
            Server->CaPem = J["caPem"].get<std::string>();
            Server->LeafSha256 = J["leafSha256"].get<std::string>();
            Server->CaSha256 = J["caSha256"].get<std::string>();
            GServer = std::move(Server);
        }

        static void TearDownTestSuite() { GServer.reset(); }

        void SetUp() override {
            if (!GServer) {
                GTEST_SKIP() << "conformance server not available: " << GServerWhy;
            }
        }

        bool IsCurl() const { return GetParam() == "Curl"; }

        /** The transport under test; bTrustTestCa gives curl the server's CA (WinHTTP can't take one). */
        std::unique_ptr<IJamTransport> Make(const bool bTrustTestCa = true) const {
            if (IsCurl()) {
                return CreateCurlJamTransport({.CaBundlePem = bTrustTestCa ? GServer->CaPem : std::string()});
            }
            return CreateJamTransport();
        }

        static std::string Http(const std::string& Path) { return "http://127.0.0.1:" + std::to_string(GServer->Port) + Path; }
        static std::string Https(const std::string& Path) { return "https://127.0.0.1:" + std::to_string(GServer->TlsPort) + Path; }
        static std::string Ws(const std::string& Path = "/ws/echo") { return "ws://127.0.0.1:" + std::to_string(GServer->Port) + Path; }
        static std::string Wss(const std::string& Path = "/ws/echo") { return "wss://127.0.0.1:" + std::to_string(GServer->TlsPort) + Path; }

        /** Opens ws://…/ws/echo or fails the test. */
        std::unique_ptr<IJamWebSocket> Open(IJamTransport& Net) const {
            Result<std::unique_ptr<IJamWebSocket>> Socket = Net.Connect(Ws(), 5s);
            EXPECT_TRUE(Socket.has_value()) << (Socket ? "" : Socket.error().ToString());
            return Socket ? std::move(*Socket) : nullptr;
        }

        /** Sends Text and returns the next message (or nullopt and a failure). */
        static std::optional<JamWsMessage> Ask(IJamWebSocket& Socket, const std::string& Text, const std::size_t Max = MaxFrame) {
            if (Result<void> Sent = Socket.SendText(Text); !Sent) {
                ADD_FAILURE() << "send: " << Sent.error().ToString();
                return std::nullopt;
            }
            Result<JamWsMessage> Got = Socket.Receive(Max);
            if (!Got) {
                ADD_FAILURE() << "receive: " << Got.error().ToString();
                return std::nullopt;
            }
            return *Got;
        }

        /** The close code the server saw last, asked over a new socket (polls briefly: the close may still be in flight). */
        /**
         * After the transport sent a close frame (1009, 1003): read until the server's echo of it
         * (or a drop), skipping what was still in flight. Then Abort can't race the close frame:
         * with WinHTTP an immediate Abort lost it about 1 run in 8 (ADR-0275 "Consequences").
         */
        static void AwaitServerCloseEcho(IJamWebSocket& Socket) {
            for (int Attempt = 0; Attempt < 8; ++Attempt) {
                Result<JamWsMessage> R = Socket.Receive(MaxFrame);
                if (!R || R->bClosed) {
                    return;
                }
            }
        }

        std::uint16_t ServerLastClose(IJamTransport& Net, const std::uint16_t Expected) const {
            std::string Last;
            for (int Attempt = 0; Attempt < 40; ++Attempt) {
                std::unique_ptr<IJamWebSocket> Probe = Open(Net);
                if (!Probe) {
                    return 0;
                }
                const std::optional<JamWsMessage> Reply = Ask(*Probe, "cmd:lastclose");
                Probe->Close(1000);
                Probe->Abort();
                if (!Reply) {
                    return 0;
                }
                Last = Reply->Text;
                if (Last == "lastclose:" + std::to_string(Expected)) {
                    return Expected;
                }
                std::this_thread::sleep_for(50ms);
            }
            return static_cast<std::uint16_t>(std::stoi(Last.substr(Last.find(':') + 1)));
        }
    };

    // ------------------------------------------------------------------ REST

    TEST_P(JamTransportConformance, RestGetSendsJsonHeadersWithoutCookieOriginOrAuth) {
        auto Net = Make();
        Result<JamHttpResponse> R = Net->Request("GET", Http("/rest/echo"), {}, 5s);
        ASSERT_TRUE(R) << R.error().ToString();
        EXPECT_EQ(R->Status, 200);
        EXPECT_TRUE(R->TlsCertSha256.empty()) << "plain http has no certificate";
        const nlohmann::json J = nlohmann::json::parse(R->Body);
        EXPECT_EQ(J["method"], "GET");
        EXPECT_EQ(J["contentType"], "application/json");
        EXPECT_EQ(J["accept"], "application/json");
        EXPECT_FALSE(J["hasCookie"].get<bool>());
        EXPECT_FALSE(J["hasOrigin"].get<bool>());
        EXPECT_FALSE(J["hasAuthorization"].get<bool>());
    }

    TEST_P(JamTransportConformance, RestPostSendsTheBody) {
        auto Net = Make();
        const std::string Body = R"({"name":"Test room","n":1})";
        Result<JamHttpResponse> R = Net->Request("POST", Http("/rest/echo"), Body, 5s);
        ASSERT_TRUE(R) << R.error().ToString();
        EXPECT_EQ(R->Status, 200);
        const nlohmann::json J = nlohmann::json::parse(R->Body);
        EXPECT_EQ(J["method"], "POST");
        EXPECT_EQ(J["body"], Body);
    }

    TEST_P(JamTransportConformance, RestErrorStatusIsAResponseNotAFailure) {
        auto Net = Make();
        Result<JamHttpResponse> R = Net->Request("GET", Http("/rest/status/418"), {}, 5s);
        ASSERT_TRUE(R) << R.error().ToString();
        EXPECT_EQ(R->Status, 418);
        EXPECT_EQ(nlohmann::json::parse(R->Body)["status"], 418);
    }

    TEST_P(JamTransportConformance, RestDoesNotFollowRedirects) {
        auto Net = Make();
        Result<JamHttpResponse> R = Net->Request("GET", Http("/rest/redirect"), {}, 5s);
        ASSERT_TRUE(R) << R.error().ToString();
        EXPECT_EQ(R->Status, 302);
    }

    TEST_P(JamTransportConformance, RestRefusesABodyOverTheCap) {
        auto Net = Make();
        Result<JamHttpResponse> R = Net->Request("GET", Http("/rest/big"), {}, 5s);
        ASSERT_FALSE(R);
        EXPECT_EQ(R.error().Code, ErrorCode::IoError) << R.error().ToString();
    }

    TEST_P(JamTransportConformance, RestTimesOut) {
        auto Net = Make();
        const auto T0 = std::chrono::steady_clock::now();
        Result<JamHttpResponse> R = Net->Request("GET", Http("/rest/slow"), {}, 700ms);
        ASSERT_FALSE(R);
        EXPECT_EQ(R.error().Code, ErrorCode::Timeout) << R.error().ToString();
        const auto Elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - T0);
        // Bounded, not exact: curl stops at ~700 ms, WinHTTP overshoots short timeouts by about 3 s.
        EXPECT_LT(Elapsed, 10s) << Elapsed.count() << " ms";
    }

    TEST_P(JamTransportConformance, PlainHttpAndWsAreLoopbackOnly) {
        // Refused before any connection is attempted: nothing leaves this machine.
        auto Net = Make();
        Result<JamHttpResponse> R = Net->Request("GET", "http://jam.invalid/v1/meta", {}, 1s);
        ASSERT_FALSE(R);
        EXPECT_EQ(R.error().Code, ErrorCode::InvalidArgument);
        Result<std::unique_ptr<IJamWebSocket>> S = Net->Connect("ws://jam.invalid/ws", 1s);
        ASSERT_FALSE(S);
        EXPECT_EQ(S.error().Code, ErrorCode::InvalidArgument);
    }

    // ------------------------------------------------------------------ WebSocket

    TEST_P(JamTransportConformance, WsEchoesUtf8Text) {
        auto Net = Make();
        auto Socket = Open(*Net);
        ASSERT_TRUE(Socket);
        EXPECT_TRUE(Socket->GetTlsCertSha256().empty());
        const std::string Text = "h\xC3\xA9llo \xE2\x9C\x93 {\"type\":\"ping\"}";
        const auto Reply = Ask(*Socket, Text);
        ASSERT_TRUE(Reply);
        EXPECT_FALSE(Reply->bClosed);
        EXPECT_EQ(Reply->Text, Text);
    }

    TEST_P(JamTransportConformance, WsSendsNoOriginOrCookie) {
        auto Net = Make();
        auto Socket = Open(*Net);
        ASSERT_TRUE(Socket);
        const auto Reply = Ask(*Socket, "cmd:headers");
        ASSERT_TRUE(Reply);
        const nlohmann::json H = nlohmann::json::parse(Reply->Text);
        EXPECT_FALSE(H.contains("origin"));
        EXPECT_FALSE(H.contains("cookie"));
        EXPECT_FALSE(H.contains("authorization"));
    }

    TEST_P(JamTransportConformance, WsReassemblesFragmentsAroundAControlFrame) {
        auto Net = Make();
        auto Socket = Open(*Net);
        ASSERT_TRUE(Socket);
        const auto Reply = Ask(*Socket, "cmd:frag:4:abcdefghijklmnopqrstuvwxyz");
        ASSERT_TRUE(Reply);
        EXPECT_FALSE(Reply->bClosed);
        EXPECT_EQ(Reply->Text, "abcdefghijklmnopqrstuvwxyz");
    }

    TEST_P(JamTransportConformance, WsAnswersServerPingsByItself) {
        auto Net = Make();
        auto Socket = Open(*Net);
        ASSERT_TRUE(Socket);
        const auto Reply = Ask(*Socket, "cmd:ping");
        ASSERT_TRUE(Reply);
        EXPECT_EQ(Reply->Text, "pong:p1");
    }

    TEST_P(JamTransportConformance, WsCarriesLargeMessagesBothWays) {
        auto Net = Make();
        auto Socket = Open(*Net);
        ASSERT_TRUE(Socket);
        const std::string Up = "len:" + std::string(1024 * 1024, 'u');
        const auto Count = Ask(*Socket, Up);
        ASSERT_TRUE(Count);
        EXPECT_EQ(Count->Text, "len:" + std::to_string(Up.size()));
        const auto Down = Ask(*Socket, "cmd:big:200000");
        ASSERT_TRUE(Down);
        EXPECT_EQ(Down->Text.size(), 200000u);
    }

    TEST_P(JamTransportConformance, WsMessageAtTheCapPassesOneByteOverCloses1009) {
        auto Net = Make();
        auto Socket = Open(*Net);
        ASSERT_TRUE(Socket);
        const auto At = Ask(*Socket, "cmd:big:1000", 1000);
        ASSERT_TRUE(At);
        EXPECT_FALSE(At->bClosed);
        EXPECT_EQ(At->Text.size(), 1000u);
        const auto Over = Ask(*Socket, "cmd:big:1001", 1000);
        ASSERT_TRUE(Over);
        EXPECT_TRUE(Over->bClosed);
        EXPECT_EQ(Over->CloseCode, 1009);
        EXPECT_TRUE(Over->Text.empty());
        AwaitServerCloseEcho(*Socket);
        Socket->Abort();
        EXPECT_EQ(ServerLastClose(*Net, 1009), 1009) << "the server must see the 1009 close frame";
    }

    TEST_P(JamTransportConformance, WsBinaryFrameCloses1003) {
        auto Net = Make();
        auto Socket = Open(*Net);
        ASSERT_TRUE(Socket);
        const auto Reply = Ask(*Socket, "cmd:binary");
        ASSERT_TRUE(Reply);
        EXPECT_TRUE(Reply->bClosed);
        EXPECT_EQ(Reply->CloseCode, 1003);
        AwaitServerCloseEcho(*Socket);
        Socket->Abort();
        EXPECT_EQ(ServerLastClose(*Net, 1003), 1003);
    }

    TEST_P(JamTransportConformance, WsReportsTheServersCloseCode) {
        auto Net = Make();
        auto Socket = Open(*Net);
        ASSERT_TRUE(Socket);
        const auto Reply = Ask(*Socket, "cmd:close:4001");
        ASSERT_TRUE(Reply);
        EXPECT_TRUE(Reply->bClosed);
        EXPECT_EQ(Reply->CloseCode, 4001);
    }

    TEST_P(JamTransportConformance, WsDropWithoutCloseFrameIs1006) {
        auto Net = Make();
        auto Socket = Open(*Net);
        ASSERT_TRUE(Socket);
        const auto Reply = Ask(*Socket, "cmd:drop");
        ASSERT_TRUE(Reply);
        EXPECT_TRUE(Reply->bClosed);
        EXPECT_EQ(Reply->CloseCode, 1006);
    }

    TEST_P(JamTransportConformance, WsClientCloseCodeReachesTheServer) {
        auto Net = Make();
        auto Socket = Open(*Net);
        ASSERT_TRUE(Socket);
        ASSERT_TRUE(Ask(*Socket, "warm-up"));
        Socket->Close(4002);
        // Wait for the server's echo before Abort: with WinHTTP an immediate Abort lost the
        // close frame about 1 run in 8 (ADR-0275 "Consequences").
        Result<JamWsMessage> Echo = Socket->Receive(MaxFrame);
        ASSERT_TRUE(Echo) << Echo.error().ToString();
        EXPECT_TRUE(Echo->bClosed);
        EXPECT_EQ(Echo->CloseCode, 4002) << "the server echoes the client's close code";
        Socket->Abort();
        EXPECT_EQ(ServerLastClose(*Net, 4002), 4002);
    }

    TEST_P(JamTransportConformance, WsAbortUnblocksAReceiveOnAnotherThread) {
        auto Net = Make();
        auto Socket = Open(*Net);
        ASSERT_TRUE(Socket);
        std::atomic<bool> bDone{false};
        JamWsMessage Got;
        std::thread Reader([&] {
            Result<JamWsMessage> R = Socket->Receive(MaxFrame);
            if (R) {
                Got = *R;
            }
            bDone = true;
        });
        std::this_thread::sleep_for(300ms);
        EXPECT_FALSE(bDone.load()) << "Receive must block while nothing arrives";
        const auto T0 = std::chrono::steady_clock::now();
        Socket->Abort();
        Reader.join();
        EXPECT_LT(std::chrono::steady_clock::now() - T0, 2s);
        EXPECT_TRUE(Got.bClosed);
        EXPECT_EQ(Got.CloseCode, 1006);
        EXPECT_FALSE(Socket->SendText("after abort")) << "a send after Abort fails";
    }

    TEST_P(JamTransportConformance, WsSendWhileAnotherThreadReceives) {
        // The clients' pattern: one reader thread blocked in Receive, the writer on another.
        auto Net = Make();
        auto Socket = Open(*Net);
        ASSERT_TRUE(Socket);
        constexpr int Count = 200;
        std::vector<std::string> Got;
        std::thread Reader([&] {
            while (static_cast<int>(Got.size()) < Count) {
                Result<JamWsMessage> R = Socket->Receive(MaxFrame);
                if (!R || R->bClosed) {
                    return;
                }
                Got.push_back(R->Text);
            }
        });
        for (int I = 0; I < Count; ++I) {
            if (Result<void> Sent = Socket->SendText("m" + std::to_string(I)); !Sent) {
                ADD_FAILURE() << "send " << I << ": " << Sent.error().ToString();
                Socket->Abort(); // unblocks the reader
                break;
            }
        }
        Reader.join();
        ASSERT_EQ(static_cast<int>(Got.size()), Count);
        for (int I = 0; I < Count; ++I) {
            EXPECT_EQ(Got[static_cast<std::size_t>(I)], "m" + std::to_string(I));
        }
    }

    TEST_P(JamTransportConformance, WsSendBlocksUntilAStalledServerReadsThenCompletes) {
        // Back-pressure: the server stops reading for 1.5 s; a 32 MB message can't fit in the
        // socket buffers, so SendText waits for the server instead of failing or dropping data.
        auto Net = Make();
        auto Socket = Open(*Net);
        ASSERT_TRUE(Socket);
        const auto Stalled = Ask(*Socket, "cmd:stall:1500");
        ASSERT_TRUE(Stalled);
        ASSERT_EQ(Stalled->Text, "stalled");
        const std::string Big = "len:" + std::string(32 * 1024 * 1024, 'b');
        const auto T0 = std::chrono::steady_clock::now();
        Result<void> Sent = Socket->SendText(Big);
        const auto Took = std::chrono::steady_clock::now() - T0;
        ASSERT_TRUE(Sent) << Sent.error().ToString();
        EXPECT_GT(Took, 500ms) << "the send should have waited for the stalled reader";
        Result<JamWsMessage> Count = Socket->Receive(MaxFrame);
        ASSERT_TRUE(Count);
        EXPECT_EQ(Count->Text, "len:" + std::to_string(Big.size()));
    }

    TEST_P(JamTransportConformance, WsRefusedUpgradeReportsTheStatus) {
        auto Net = Make();
        Result<std::unique_ptr<IJamWebSocket>> S = Net->Connect(Ws("/ws/refuse"), 5s);
        ASSERT_FALSE(S);
        EXPECT_EQ(S.error().Code, ErrorCode::HttpError) << S.error().ToString();
        EXPECT_EQ(S.error().HttpStatus, 403);
    }

    TEST_P(JamTransportConformance, WsConnectTimesOutOnASilentServer) {
        auto Net = Make();
        const auto T0 = std::chrono::steady_clock::now();
        Result<std::unique_ptr<IJamWebSocket>> S = Net->Connect(Ws("/ws/hang"), 700ms);
        ASSERT_FALSE(S);
        EXPECT_EQ(S.error().Code, ErrorCode::Timeout) << S.error().ToString();
        const auto Elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - T0);
        // Bounded, not exact: curl stops at ~700 ms, WinHTTP overshoots short timeouts by about 3 s.
        EXPECT_LT(Elapsed, 10s) << Elapsed.count() << " ms";
    }

    // ------------------------------------------------------------------ TLS

    TEST_P(JamTransportConformance, TlsRefusesAnUntrustedCertificate) {
        auto Net = Make(false);
        Result<JamHttpResponse> R = Net->Request("GET", Https("/rest/echo"), {}, 5s);
        EXPECT_FALSE(R) << "REST accepted a certificate from an unknown CA";
        Result<std::unique_ptr<IJamWebSocket>> S = Net->Connect(Wss(), 5s);
        EXPECT_FALSE(S) << "the socket accepted a certificate from an unknown CA";
    }

    TEST_P(JamTransportConformance, TlsReportsTheLeafCertificateSha256) {
        if (!IsCurl()) {
            GTEST_SKIP() << "WinHTTP has no per-session trust anchor; the test CA isn't in the Windows store";
        }
        auto Net = Make(true);
        Result<JamHttpResponse> R = Net->Request("POST", Https("/rest/echo"), "{}", 5s);
        ASSERT_TRUE(R) << R.error().ToString();
        EXPECT_EQ(R->Status, 200);
        EXPECT_EQ(R->TlsCertSha256, GServer->LeafSha256);
        EXPECT_NE(R->TlsCertSha256, GServer->CaSha256) << "the leaf, not the CA the server also sent";
        Result<std::unique_ptr<IJamWebSocket>> S = Net->Connect(Wss(), 5s);
        ASSERT_TRUE(S) << S.error().ToString();
        EXPECT_EQ((*S)->GetTlsCertSha256(), GServer->LeafSha256);
        const auto Reply = Ask(**S, "over tls");
        ASSERT_TRUE(Reply);
        EXPECT_EQ(Reply->Text, "over tls");
        const auto Large = Ask(**S, "cmd:big:200000");
        ASSERT_TRUE(Large);
        EXPECT_EQ(Large->Text.size(), 200000u);
    }

    std::vector<std::string> Transports() {
#ifdef _WIN32
        return {"WinHttp", "Curl"};
#else
        return {"Curl"};
#endif
    }

    INSTANTIATE_TEST_SUITE_P(Transports, JamTransportConformance, ::testing::ValuesIn(Transports()),
                             [](const ::testing::TestParamInfo<std::string>& Info) { return Info.param; });
} // namespace
