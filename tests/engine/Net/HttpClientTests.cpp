#include <gtest/gtest.h>

#include <curl/curl.h>

#include "engine/Public/Net/HttpClient.h"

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

// The hardened triplet (triplets/x64-windows-ytm.cmake) must actually take effect.
TEST(HttpClient, CurlBuildIsHttpOnlyWithoutRiskyAuthOrCookieEngine) {
    const curl_version_info_data* Info = curl_version_info(CURLVERSION_NOW);
    ASSERT_NE(Info, nullptr);
    for (const char* const* Protocol = Info->protocols; *Protocol; ++Protocol) {
        const std::string Name = *Protocol;
        EXPECT_TRUE(Name == "http" || Name == "https") << "unexpected protocol compiled in: " << Name;
    }
    EXPECT_FALSE(Info->features & CURL_VERSION_NTLM) << "NTLM must be disabled";
    EXPECT_FALSE(Info->features & CURL_VERSION_SPNEGO) << "Negotiate must be disabled";
    EXPECT_FALSE(Info->features & CURL_VERSION_KERBEROS5) << "Kerberos must be disabled";
    EXPECT_TRUE(Info->features & CURL_VERSION_SSL);
    EXPECT_TRUE(Info->features & CURL_VERSION_HTTP2);
    EXPECT_TRUE(Info->features & CURL_VERSION_BROTLI);
    EXPECT_NE(std::string(Info->ssl_version).find("Schannel"), std::string::npos) << Info->ssl_version;
}

TEST(HttpClient, LIVE_FetchesMusicYoutubeHomeOverHttp2) {
    HttpClient Client("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/149.0.0.0 Safari/537.36");
    const auto Response = Client.Send(HttpRequest{.Url = "https://music.youtube.com/", .MaxRetries = 0});
    ASSERT_TRUE(Response) << Response.error().ToString();
    EXPECT_EQ(Response->Status, 200);
    EXPECT_NE(Response->Body.find("ytcfg"), std::string::npos);
}
