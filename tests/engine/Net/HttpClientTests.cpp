#include <gtest/gtest.h>

#include <stdexcept>

#include <curl/curl.h>

#include "engine/Public/Net/HttpClient.h"
#include "tests/engine/Assistant/FakeLlmServer.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

TEST(HttpClient, RefusesPlainHttp) {
    HttpClient Client("ytm-tests");
    const auto Response = Client.Send(HttpRequest{.Url = "http://music.youtube.com/"});
    ASSERT_FALSE(Response);
    EXPECT_EQ(Response.error().Code, ErrorCode::InvalidArgument);
}

// 13.7: plain http only to a literal loopback IP, and only when the request asks for it.
TEST(HttpClient, LoopbackHttpNeedsTheFlagAndALiteralLoopbackIp) {
    HttpClient Client("ytm-tests");
    EXPECT_FALSE(Client.Send(HttpRequest{.Url = "http://127.0.0.1:9/"})) << "flag off";
    HttpRequest Named{.Url = "http://localhost:9/"};
    Named.bAllowLoopbackHttp = true;
    const auto R = Client.Send(Named);
    ASSERT_FALSE(R);
    EXPECT_EQ(R.error().Code, ErrorCode::InvalidArgument) << "names are refused, only literal IPs";
    for (const char* Ok : {"http://127.0.0.1", "http://127.0.0.1:11434/v1", "http://127.255.0.9/x", "http://[::1]:1234/v1"}) {
        EXPECT_TRUE(HttpClient::IsLoopbackHttpUrl(Ok)) << Ok;
    }
    for (const char* Bad : {"http://127.0.0.1.nip.io/", "http://0x7f.0.0.1/", "http://127.000.0.1/", "http://a@127.0.0.1/", "http://[::2]/",
                            "http://127.0.0.1:0/", "http://127.0.0.1:99999/", "https://127.0.0.1/", "http://10.0.0.1/"}) {
        EXPECT_FALSE(HttpClient::IsLoopbackHttpUrl(Bad)) << Bad;
    }
}

// ADR-0236: a trailing dot or a fifth label makes it a DNS name to curl (resolved, and the proxy skipped for it).
TEST(HttpClient, LoopbackCheckAcceptsOnlyExactLiterals) {
    for (const char* Bad : {"http://127.0.0.1./", "http://127.0.0.1.", "http://127.0.0.1.:11434/v1", "http://127.0.0.1..", "http://127.0.0.1.5/",
                            "http://127.0.0.1.evil/", "http://127.0.0.1.evil:8080/v1", "http://127.0.0.1.0.0.1/",
                            "http://.127.0.0.1/", "http://127..0.1/", "http://127.0.0/", "http://127.0.0.1:/", "http://[::1]:/", "http://127.0.0.1%2e/",
                            "http://127.0.0.1 /", "http:///"}) {
        EXPECT_FALSE(HttpClient::IsLoopbackHttpUrl(Bad)) << Bad;
    }
    HttpClient Client("ytm-tests");
    HttpRequest Dotted{.Url = "http://127.0.0.1.:9/"};
    Dotted.bAllowLoopbackHttp = true;
    const auto R = Client.Send(Dotted);
    ASSERT_FALSE(R);
    EXPECT_EQ(R.error().Code, ErrorCode::InvalidArgument) << "refused before curl sees it";
}

// ADR-0236: a request that changes something is never sent twice once it may have arrived.
TEST(HttpClient, OnlyIdempotentRequestsAreRetriedAfterReachingTheServer) {
    EXPECT_TRUE(HttpClient::IsIdempotent(HttpRequest{.Method = HttpMethod::Get}));
    EXPECT_TRUE(HttpClient::IsIdempotent(HttpRequest{.Method = HttpMethod::Put}));
    EXPECT_TRUE(HttpClient::IsIdempotent(HttpRequest{.Method = HttpMethod::Delete}));
    EXPECT_FALSE(HttpClient::IsIdempotent(HttpRequest{.Method = HttpMethod::Post})) << "POST is not idempotent by default";
    EXPECT_TRUE(HttpClient::IsIdempotent(HttpRequest{.Method = HttpMethod::Post, .Replay = HttpReplay::Idempotent}));
    EXPECT_FALSE(HttpClient::IsIdempotent(HttpRequest{.Method = HttpMethod::Get, .Replay = HttpReplay::NotIdempotent}));

    const Result<HttpResponse> Status503 = HttpResponse{.Status = 503};
    const Result<HttpResponse> Status429 = HttpResponse{.Status = 429};
    const Result<HttpResponse> Timeout = MakeError(ErrorCode::Timeout, "t");
    const Result<HttpResponse> Network = MakeError(ErrorCode::NetworkUnavailable, "n");
    EXPECT_TRUE(HttpClient::IsRetryable(true, Status503, false));
    EXPECT_TRUE(HttpClient::IsRetryable(true, Status429, false));
    EXPECT_TRUE(HttpClient::IsRetryable(true, Timeout, false));
    EXPECT_TRUE(HttpClient::IsRetryable(true, Network, false));
    EXPECT_FALSE(HttpClient::IsRetryable(false, Status503, false)) << "a 5xx may come after the change was made";
    EXPECT_FALSE(HttpClient::IsRetryable(false, Status429, false));
    EXPECT_FALSE(HttpClient::IsRetryable(false, Timeout, false)) << "a timeout may come after the server acted";
    EXPECT_FALSE(HttpClient::IsRetryable(false, Network, false)) << "a reset after sending";
    EXPECT_TRUE(HttpClient::IsRetryable(false, Network, true)) << "the connection never opened: nothing was sent";
    EXPECT_FALSE(HttpClient::IsRetryable(true, HttpResponse{.Status = 404}, false));
}

TEST(HttpClient, ANonIdempotentPostReachesALocalServerOnceEvenOnA5xx) {
    TestSupport::FakeLlmServer Server; // unscripted replies are HTTP 500
    HttpClient Client("ytm-tests");
    const auto SendTo = [&](HttpRequest Request) {
        Request.Url = Server.Url("/x");
        Request.bAllowLoopbackHttp = true;
        Request.MaxRetries = 1; // one retry keeps the backoff short (500 ms)
        return Client.Send(Request);
    };
    const auto Created = SendTo(HttpRequest{.Method = HttpMethod::Post, .Body = "{}", .Replay = HttpReplay::NotIdempotent});
    ASSERT_TRUE(Created) << Created.error().ToString();
    EXPECT_EQ(Created->Status, 500);
    EXPECT_EQ(Server.Requests().size(), 1u) << "a create must not be sent twice";

    ASSERT_TRUE(SendTo(HttpRequest{.Method = HttpMethod::Post, .Body = "{}"}));
    EXPECT_EQ(Server.Requests().size(), 2u) << "a plain POST is not idempotent either";

    ASSERT_TRUE(SendTo(HttpRequest{.Method = HttpMethod::Post, .Body = "{}", .Replay = HttpReplay::Idempotent}));
    EXPECT_EQ(Server.Requests().size(), 4u) << "a read-only POST (browse) is still retried";
}

TEST(HttpClient, ASinkThatThrowsAbortsTheTransferInsteadOfUnwindingThroughCurl) {
    // The sink runs inside libcurl's C write callback; an exception there unwound through C
    // frames (undefined behaviour). It now becomes an error from Send.
    TestSupport::FakeLlmServer Server;
    Server.Push(TestSupport::FakeLlmServer::Reply{.Chunks = {"first chunk", "second chunk"}});
    HttpClient Client("ytm-tests");
    HttpRequest Request{.Method = HttpMethod::Post, .Url = Server.Url("/stream"), .Body = "{}"};
    Request.bAllowLoopbackHttp = true;
    int Calls = 0;
    Request.OnBodyChunk = [&](std::string_view) -> bool {
        ++Calls;
        throw std::runtime_error("sink failed");
    };
    const auto Response = Client.Send(Request);
    ASSERT_FALSE(Response);
    EXPECT_EQ(Response.error().Code, ErrorCode::IoError);
    EXPECT_NE(Response.error().Message.find("sink failed"), std::string::npos) << Response.error().Message;
    EXPECT_EQ(Calls, 1) << "the transfer stopped at the first throw";
}

TEST(HttpClient, LogDescriptionDropsSchemeQueryAndFragment) {
    EXPECT_EQ(HttpClient::DescribeForLog(HttpMethod::Post, "https://music.youtube.com/youtubei/v1/browse?prettyPrint=false&key=SECRET"),
              "POST music.youtube.com/youtubei/v1/browse");
    EXPECT_EQ(HttpClient::DescribeForLog(HttpMethod::Get, "https://rr1.googlevideo.com/videoplayback?sig=abc#x"),
              "GET rr1.googlevideo.com/videoplayback");
}

TEST(HttpClient, BackoffIsExponentialCappedWithBoundedJitter) {
    EXPECT_EQ(HttpClient::ComputeBackoff(1, 0.0), 500ms);
    EXPECT_EQ(HttpClient::ComputeBackoff(2, 0.0), 1000ms);
    EXPECT_EQ(HttpClient::ComputeBackoff(3, 0.0), 2000ms);
    EXPECT_EQ(HttpClient::ComputeBackoff(20, 0.0), 8000ms);
    EXPECT_EQ(HttpClient::ComputeBackoff(1, 1.0), 650ms) << "max 30% jitter";
}

// The hardened triplet (triplets/x64-windows-ytm.cmake) must actually take effect. ws/wss are
// compiled in for the curl Jam transport (ADR-0275); HttpClient itself allows only http/https
// through CURLOPT_PROTOCOLS_STR.
TEST(HttpClient, CurlBuildIsHttpOnlyWithoutRiskyAuthOrCookieEngine) {
    const curl_version_info_data* Info = curl_version_info(CURLVERSION_NOW);
    ASSERT_NE(Info, nullptr);
    bool bHasWss = false;
    for (const char* const* Protocol = Info->protocols; *Protocol; ++Protocol) {
        const std::string Name = *Protocol;
        EXPECT_TRUE(Name == "http" || Name == "https" || Name == "ws" || Name == "wss") << "unexpected protocol compiled in: " << Name;
        bHasWss = bHasWss || Name == "wss";
    }
    EXPECT_TRUE(bHasWss) << "curl[websockets] is missing: the curl Jam transport needs it";
    EXPECT_FALSE(Info->features & CURL_VERSION_NTLM) << "NTLM must be disabled";
    EXPECT_FALSE(Info->features & CURL_VERSION_SPNEGO) << "Negotiate must be disabled";
    EXPECT_FALSE(Info->features & CURL_VERSION_KERBEROS5) << "Kerberos must be disabled";
    EXPECT_TRUE(Info->features & CURL_VERSION_SSL);
    EXPECT_TRUE(Info->features & CURL_VERSION_HTTP2);
    EXPECT_TRUE(Info->features & CURL_VERSION_BROTLI);
#if defined(_WIN32)
    EXPECT_NE(std::string(Info->ssl_version).find("Schannel"), std::string::npos) << Info->ssl_version;
#else
    // Android has no system TLS for NDK code: curl uses the pinned OpenSSL 3.5 LTS (ADR-0248).
    EXPECT_NE(std::string(Info->ssl_version).find("OpenSSL/3.5."), std::string::npos) << Info->ssl_version;
#endif
}

TEST(HttpClient, LIVE_FetchesMusicYoutubeHomeOverHttp2) {
    HttpClient Client("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/149.0.0.0 Safari/537.36");
    const auto Response = Client.Send(HttpRequest{.Url = "https://music.youtube.com/", .MaxRetries = 0});
    ASSERT_TRUE(Response) << Response.error().ToString();
    EXPECT_EQ(Response->Status, 200);
    EXPECT_NE(Response->Body.find("ytcfg"), std::string::npos);
}

// ADR-0238: the Windows proxy bypass list is honoured, translated to curl's NOPROXY form.
TEST(HttpClient, ProxyBypassListBecomesCurlNoProxy) {
    EXPECT_EQ(HttpClient::ProxyBypassToNoProxy(""), "");
    EXPECT_EQ(HttpClient::ProxyBypassToNoProxy("*.corp.example;intranet;10.*;192.168.1.*"),
              ".corp.example,intranet,10.0.0.0/8,192.168.1.0/24");
    EXPECT_EQ(HttpClient::ProxyBypassToNoProxy("<local>"), "localhost,127.0.0.1,::1");
    EXPECT_EQ(HttpClient::ProxyBypassToNoProxy("a.example; b.example ;;a.example"), "a.example,b.example") << "spaces, empties, duplicates";
    EXPECT_EQ(HttpClient::ProxyBypassToNoProxy("http://web.example"), "web.example");
    EXPECT_EQ(HttpClient::ProxyBypassToNoProxy("foo*bar.example;*.*.example;host:8080;300.*;1.2.3.4.*;bad/host"), "")
        << "inexpressible entries are dropped, not widened";
    EXPECT_EQ(HttpClient::ProxyBypassToNoProxy("a.example;*"), "*");
    EXPECT_EQ(HttpClient::ProxyBypassToNoProxy("fe80::1"), "fe80::1");
}
