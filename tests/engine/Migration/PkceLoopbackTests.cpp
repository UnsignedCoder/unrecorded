// PKCE helpers and the one-shot OAuth loopback listener (ADR-0192). The listener tests open a
// real socket on 127.0.0.1 and talk to it with a raw client: no browser, no Spotify.
#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <future>
#include <string>
#include <thread>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include "engine/Public/Migration/OAuthLoopback.h"
#include "engine/Public/Migration/Pkce.h"

using namespace unsignedhx;

namespace {
    /** Sends one raw HTTP request to 127.0.0.1:Port and returns the answer ("" if the connection was refused). */
    std::string RawRequest(const std::uint16_t Port, const std::string& Request) {
        WSADATA Data{};
        WSAStartup(MAKEWORD(2, 2), &Data);
        const SOCKET S = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in Addr{};
        Addr.sin_family = AF_INET;
        Addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        Addr.sin_port = htons(Port);
        std::string Out;
        if (connect(S, reinterpret_cast<sockaddr*>(&Addr), sizeof(Addr)) == 0) {
            send(S, Request.data(), static_cast<int>(Request.size()), 0);
            char Buffer[4096];
            int N = 0;
            while ((N = recv(S, Buffer, sizeof(Buffer), 0)) > 0) {
                Out.append(Buffer, static_cast<std::size_t>(N));
            }
        }
        closesocket(S);
        WSACleanup();
        return Out;
    }

    std::string Get(const std::string& Target) { return "GET " + Target + " HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n"; }

    constexpr const char* State = "state-0123456789abcdef-0123456789";
} // namespace

TEST(Pkce, Rfc7636AppendixBChallenge) {
    // RFC 7636 Appendix B test vector.
    EXPECT_EQ(Pkce::ChallengeS256("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk"), "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM");
}

TEST(Pkce, VerifierAndStateAreRandomAndWellFormed) {
    Result<std::string> A = Pkce::MakeVerifier();
    Result<std::string> B = Pkce::MakeVerifier();
    ASSERT_TRUE(A && B);
    EXPECT_EQ(A->size(), 64u);
    EXPECT_TRUE(Pkce::IsValidVerifier(*A));
    EXPECT_NE(*A, *B);
    Result<std::string> S = Pkce::MakeState();
    ASSERT_TRUE(S);
    EXPECT_EQ(S->size(), 43u);
    EXPECT_FALSE(Pkce::IsValidVerifier("short"));
    EXPECT_FALSE(Pkce::IsValidVerifier(std::string(43, '+')));
}

TEST(Pkce, Base64UrlHasNoPadding) {
    const std::array<std::uint8_t, 1> One{0xFF};
    const std::array<std::uint8_t, 2> Two{0xFF, 0xFE};
    EXPECT_EQ(Pkce::Base64Url(One), "_w");
    EXPECT_EQ(Pkce::Base64Url(Two), "__4");
}

TEST(Pkce, ConstantTimeEqualsAndFormCoding) {
    EXPECT_TRUE(Pkce::ConstantTimeEquals("abc", "abc"));
    EXPECT_FALSE(Pkce::ConstantTimeEquals("abc", "abd"));
    EXPECT_FALSE(Pkce::ConstantTimeEquals("abc", "abcd"));
    EXPECT_EQ(Pkce::FormEncode("a b&c=d/é"), "a%20b%26c%3Dd%2F%C3%A9");
    EXPECT_EQ(Pkce::FormDecode("a+b%26c%3d%zz%"), "a b&c=%zz%");
}

TEST(OAuthLoopback, ParsesTheCallbackAndKeepsTheFirstOfDuplicates) {
    std::string Code, St, Err;
    EXPECT_EQ(OAuthLoopbackListener::ParseRequestLine("GET /callback?code=abc%2Fd&state=xyz&code=evil HTTP/1.1\r\n\r\n", "/callback", Code, St, Err), 200);
    EXPECT_EQ(Code, "abc/d");
    EXPECT_EQ(St, "xyz");
    EXPECT_EQ(OAuthLoopbackListener::ParseRequestLine("GET /callback?error=access_denied&state=s HTTP/1.1\r\n", "/callback", Code, St, Err), 200);
    EXPECT_EQ(Err, "access_denied");
    EXPECT_EQ(OAuthLoopbackListener::ParseRequestLine("GET /other?code=a HTTP/1.1\r\n", "/callback", Code, St, Err), 404);
    EXPECT_EQ(OAuthLoopbackListener::ParseRequestLine("POST /callback HTTP/1.1\r\n", "/callback", Code, St, Err), 405);
    EXPECT_EQ(OAuthLoopbackListener::ParseRequestLine("", "/callback", Code, St, Err), 400);
}

TEST(OAuthLoopback, RefusesAnEmptyStateOrBadPath) {
    EXPECT_FALSE(OAuthLoopbackListener::Bind({.ExpectedState = ""}));
    EXPECT_FALSE(OAuthLoopbackListener::Bind({.Path = "callback", .ExpectedState = State}));
}

TEST(OAuthLoopback, ReturnsTheCodeOnceAndBindsLoopbackOnly) {
    Result<std::unique_ptr<OAuthLoopbackListener>> L = OAuthLoopbackListener::Bind({.Timeout = std::chrono::seconds{10}, .ExpectedState = State});
    ASSERT_TRUE(L) << L.error().ToString();
    const std::uint16_t Port = (*L)->GetPort();
    EXPECT_EQ((*L)->GetRedirectUri(), "http://127.0.0.1:" + std::to_string(Port) + "/callback");
    auto Waiting = std::async(std::launch::async, [&] { return (*L)->WaitForCode({}); });
    const std::string Answer = RawRequest(Port, Get(std::string("/callback?code=the-code&state=") + State));
    EXPECT_NE(Answer.find("200 OK"), std::string::npos);
    EXPECT_NE(Answer.find("Content-Security-Policy: default-src 'none'"), std::string::npos);
    EXPECT_EQ(Answer.find("the-code"), std::string::npos) << "nothing from the request is echoed";
    Result<std::string> Code = Waiting.get();
    ASSERT_TRUE(Code);
    EXPECT_EQ(*Code, "the-code");
    // Single use: the socket is closed, so a second request is refused, and a second wait fails.
    EXPECT_EQ(RawRequest(Port, Get(std::string("/callback?code=second&state=") + State)), "");
    EXPECT_EQ((*L)->WaitForCode({}).error().Code, ErrorCode::InvalidState);
}

TEST(OAuthLoopback, AWrongStateIsRefusedAndDoesNotEndTheSignIn) {
    Result<std::unique_ptr<OAuthLoopbackListener>> L = OAuthLoopbackListener::Bind({.Timeout = std::chrono::seconds{10}, .ExpectedState = State});
    ASSERT_TRUE(L);
    const std::uint16_t Port = (*L)->GetPort();
    auto Waiting = std::async(std::launch::async, [&] { return (*L)->WaitForCode({}); });
    const std::string Forged = RawRequest(Port, Get("/callback?code=attacker&state=wrong-state-0000000000000000"));
    EXPECT_NE(Forged.find("400"), std::string::npos);
    EXPECT_NE(RawRequest(Port, Get("/favicon.ico")).find("404"), std::string::npos);
    RawRequest(Port, Get(std::string("/callback?code=real&state=") + State));
    Result<std::string> Code = Waiting.get();
    ASSERT_TRUE(Code);
    EXPECT_EQ(*Code, "real");
}

TEST(OAuthLoopback, TooManyStrayRequestsEndIt) {
    Result<std::unique_ptr<OAuthLoopbackListener>> L =
        OAuthLoopbackListener::Bind({.Timeout = std::chrono::seconds{10}, .ExpectedState = State, .MaxStrayRequests = 2});
    ASSERT_TRUE(L);
    const std::uint16_t Port = (*L)->GetPort();
    auto Waiting = std::async(std::launch::async, [&] { return (*L)->WaitForCode({}); });
    RawRequest(Port, Get("/callback?code=a&state=bad"));
    RawRequest(Port, Get("/callback?code=b&state=bad"));
    EXPECT_EQ(Waiting.get().error().Code, ErrorCode::InvalidState);
}

// Own-code exploit review 2026-11-28: any web page can fire requests at 127.0.0.1, so by default
// no number of forged callbacks ends the sign-in; only the timeout does.
TEST(OAuthLoopback, ManyForgedCallbacksCantCancelTheSignIn) {
    Result<std::unique_ptr<OAuthLoopbackListener>> L = OAuthLoopbackListener::Bind({.Timeout = std::chrono::seconds{20}, .ExpectedState = State});
    ASSERT_TRUE(L);
    const std::uint16_t Port = (*L)->GetPort();
    auto Waiting = std::async(std::launch::async, [&] { return (*L)->WaitForCode({}); });
    for (int I = 0; I < 20; ++I) {
        RawRequest(Port, Get("/callback?code=attacker&state=forged"));
    }
    RawRequest(Port, Get(std::string("/callback?code=real&state=") + State));
    Result<std::string> Code = Waiting.get();
    ASSERT_TRUE(Code) << Code.error().ToString();
    EXPECT_EQ(*Code, "real");
}

// A client trickling one byte at a time used to reset the 5 s receive timeout on every byte and
// hold the (sequential) listener past its deadline and past Cancel.
TEST(OAuthLoopback, ATricklingClientCantHoldTheListenerPastItsDeadline) {
    for (const bool bStop : {false, true}) {
        Result<std::unique_ptr<OAuthLoopbackListener>> L =
            OAuthLoopbackListener::Bind({.Timeout = bStop ? std::chrono::seconds{60} : std::chrono::seconds{2}, .ExpectedState = State});
        ASSERT_TRUE(L);
        const std::uint16_t Port = (*L)->GetPort();
        std::atomic<bool> bDone{false};
        std::thread Trickler([&] {
            WSADATA Data{};
            WSAStartup(MAKEWORD(2, 2), &Data);
            const SOCKET S = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            sockaddr_in Addr{};
            Addr.sin_family = AF_INET;
            Addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            Addr.sin_port = htons(Port);
            if (connect(S, reinterpret_cast<sockaddr*>(&Addr), sizeof(Addr)) == 0) {
                const auto Until = std::chrono::steady_clock::now() + std::chrono::seconds{15};
                while (!bDone && std::chrono::steady_clock::now() < Until) {
                    if (send(S, "G", 1, 0) != 1) {
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds{200});
                }
            }
            closesocket(S);
            WSACleanup();
        });
        std::stop_source Stop;
        const auto Start = std::chrono::steady_clock::now();
        auto Waiting = std::async(std::launch::async, [&] { return (*L)->WaitForCode(Stop.get_token()); });
        if (bStop) {
            std::this_thread::sleep_for(std::chrono::milliseconds{700});
            Stop.request_stop();
        }
        const Result<std::string> Code = Waiting.get();
        const auto Took = std::chrono::steady_clock::now() - Start;
        bDone = true;
        Trickler.join();
        ASSERT_FALSE(Code);
        EXPECT_EQ(Code.error().Code, bStop ? ErrorCode::Cancelled : ErrorCode::Timeout);
        EXPECT_LT(Took, std::chrono::seconds{5}) << "the listener must not wait on the trickling client";
    }
}

TEST(OAuthLoopback, DeclinedSignInIsCancelled) {
    Result<std::unique_ptr<OAuthLoopbackListener>> L = OAuthLoopbackListener::Bind({.Timeout = std::chrono::seconds{10}, .ExpectedState = State});
    ASSERT_TRUE(L);
    const std::uint16_t Port = (*L)->GetPort();
    auto Waiting = std::async(std::launch::async, [&] { return (*L)->WaitForCode({}); });
    RawRequest(Port, Get(std::string("/callback?error=access_denied&state=") + State));
    EXPECT_EQ(Waiting.get().error().Code, ErrorCode::Cancelled);
}

TEST(OAuthLoopback, TimesOutAndHonoursTheStopToken) {
    Result<std::unique_ptr<OAuthLoopbackListener>> L = OAuthLoopbackListener::Bind({.Timeout = std::chrono::milliseconds{300}, .ExpectedState = State});
    ASSERT_TRUE(L);
    EXPECT_EQ((*L)->WaitForCode({}).error().Code, ErrorCode::Timeout);

    Result<std::unique_ptr<OAuthLoopbackListener>> L2 = OAuthLoopbackListener::Bind({.Timeout = std::chrono::seconds{30}, .ExpectedState = State});
    ASSERT_TRUE(L2);
    std::stop_source Stop;
    auto Waiting = std::async(std::launch::async, [&] { return (*L2)->WaitForCode(Stop.get_token()); });
    std::this_thread::sleep_for(std::chrono::milliseconds{100});
    Stop.request_stop();
    EXPECT_EQ(Waiting.get().error().Code, ErrorCode::Cancelled);
}

TEST(OAuthLoopback, ATakenPortIsAnError) {
    Result<std::unique_ptr<OAuthLoopbackListener>> First = OAuthLoopbackListener::Bind({.ExpectedState = State});
    ASSERT_TRUE(First);
    Result<std::unique_ptr<OAuthLoopbackListener>> Second = OAuthLoopbackListener::Bind({.Port = (*First)->GetPort(), .ExpectedState = State});
    ASSERT_FALSE(Second);
    EXPECT_EQ(Second.error().Code, ErrorCode::IoError);
}
