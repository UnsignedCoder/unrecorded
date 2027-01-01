#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>

#include <nlohmann/json.hpp>

#include "engine/Public/InnerTube/ContextBootstrap.h"
#include "engine/Public/InnerTube/InnerTubeClient.h"
#include "engine/Public/Net/HttpClient.h"
#include "engine/Public/Stream/CipherSolver.h"
#include "engine/Public/Stream/JsSandbox.h"
#include "engine/Public/Stream/StreamResolver.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;
using namespace unsignedhx::StreamParsing;

TEST(StreamParsing, QueryHelpersRoundTrip) {
    EXPECT_EQ(UrlDecode("a%2Bb+c%3D%zz"), "a+b c=%zz");
    EXPECT_EQ(UrlDecode("trailing%4"), "trailing%4");
    // ADR-0236: exactly two hex digits. from_chars took a sign, so "%-1" decoded to byte 0xFF.
    EXPECT_EQ(UrlDecode("%-1"), "%-1");
    EXPECT_EQ(UrlDecode("a%-1b"), "a%-1b");
    EXPECT_EQ(UrlDecode("%+1"), "% 1") << "'+' is never a sign here; it decodes to a space as usual";
    EXPECT_EQ(UrlDecode("%0x"), "%0x");
    EXPECT_EQ(UrlDecode("% 1"), "% 1");
    EXPECT_EQ(UrlDecode("%41%6a%6A%ff"), std::string("Ajj\xff"));
    EXPECT_EQ(UrlDecode("%41"), "A") << "at the very end too";
    EXPECT_EQ(UrlEncode("a b/=&"), "a%20b%2F%3D%26");
    const auto Q = ParseQuery("s=AB%3DCD&sp=sig&url=https%3A%2F%2Fx.googlevideo.com%2Fvideoplayback%3Fn%3Dabc%26itag%3D140");
    EXPECT_EQ(Q.at("s"), "AB=CD");
    EXPECT_EQ(Q.at("sp"), "sig");
    EXPECT_EQ(Q.at("url"), "https://x.googlevideo.com/videoplayback?n=abc&itag=140");
    EXPECT_EQ(GetQueryParam(Q.at("url"), "n"), "abc");
    EXPECT_EQ(GetQueryParam(Q.at("url"), "missing"), "");
    EXPECT_EQ(SetQueryParam("https://h/p?n=abc&itag=140", "n", "x/y"), "https://h/p?n=x%2Fy&itag=140");
    EXPECT_EQ(SetQueryParam("https://h/p?itag=140", "sig", "S"), "https://h/p?itag=140&sig=S");
    EXPECT_EQ(SetQueryParam("https://h/p", "sig", "S"), "https://h/p?sig=S");
}

TEST(StreamParsing, ExtractsSignatureTimestamp) {
    EXPECT_EQ(ExtractSignatureTimestamp("var a={x:1,signatureTimestamp:20779,y:2}"), 20779);
    EXPECT_EQ(ExtractSignatureTimestamp("foo sts: 20123,bar"), 20123);
    EXPECT_EQ(ExtractSignatureTimestamp("signatureTimestamp:12,sts:1234567"), 0);
    EXPECT_EQ(ExtractSignatureTimestamp(""), 0);
}

TEST(StreamParsing, AnOutOfRangeLoudnessIsIgnored) {
    // ADR-0235 (R-07): loudnessDb is response data. 1e300 is valid JSON but overflows the float
    // the player takes (undefined behaviour); anything implausible means "no normalisation".
    for (const char* Value : {"1e300", "-1e300", "101", "-100.5"}) {
        const auto Response = nlohmann::json::parse(std::string(R"({"playerConfig": {"audioConfig": {"loudnessDb": )") + Value + "}}}");
        EXPECT_FALSE(ParsePlayerResponse(Response).LoudnessDb.has_value()) << Value;
    }
    const auto Plausible = nlohmann::json::parse(R"({"playerConfig": {"audioConfig": {"loudnessDb": 12.5}}})");
    const PlayerInfo Info = ParsePlayerResponse(Plausible);
    ASSERT_TRUE(Info.LoudnessDb);
    EXPECT_DOUBLE_EQ(*Info.LoudnessDb, 12.5);
}

TEST(StreamParsing, ParsesPlayerResponseAndSelectsAac) {
    const auto Response = nlohmann::json::parse(R"({
        "playabilityStatus": {"status": "OK"},
        "videoDetails": {"lengthSeconds": "213"},
        "playerConfig": {"audioConfig": {"loudnessDb": -6.01}},
        "streamingData": {
            "serverAbrStreamingUrl": "https://x.googlevideo.com/sabr",
            "adaptiveFormats": [
                {"itag": 137, "mimeType": "video/mp4", "url": "https://x.googlevideo.com/v"},
                {"itag": 140, "mimeType": "audio/mp4; codecs=\"mp4a.40.2\"", "bitrate": 130677, "contentLength": "3449447", "signatureCipher": "s=AAA&url=https%3A%2F%2Fx.googlevideo.com%2Fa"},
                {"itag": 251, "mimeType": "audio/webm; codecs=\"opus\"", "bitrate": 136544, "url": "https://x.googlevideo.com/o"},
                {"itag": 999, "mimeType": "audio/mp4"},
                "garbage"
            ]
        }
    })");
    const PlayerInfo Info = ParsePlayerResponse(Response);
    EXPECT_EQ(Info.Status, "OK");
    EXPECT_FALSE(MapPlayability(Info).has_value());
    EXPECT_EQ(Info.LengthSeconds, 213);
    ASSERT_TRUE(Info.LoudnessDb);
    EXPECT_DOUBLE_EQ(*Info.LoudnessDb, -6.01);
    EXPECT_TRUE(Info.bHasSabr);
    ASSERT_EQ(Info.AudioFormats.size(), 2u); // video, URL-less itag 999 and garbage are skipped
    EXPECT_EQ(Info.AudioFormats[0].ContentLength, 3449447u);

    const AudioFormat* Auto = SelectFormat(Info.AudioFormats, AudioQuality::Auto);
    ASSERT_NE(Auto, nullptr);
    EXPECT_EQ(Auto->Itag, 140); // no 141 offered; Opus is never chosen (no decoder, ADR-0014)
    EXPECT_EQ(SelectFormat({AudioFormat{.Itag = 251, .MimeType = "audio/webm"}}, AudioQuality::Auto), nullptr);
    std::vector<AudioFormat> Premium = {{.Itag = 140, .MimeType = "audio/mp4"}, {.Itag = 141, .MimeType = "audio/mp4"}};
    EXPECT_EQ(SelectFormat(Premium, AudioQuality::Auto)->Itag, 141);
    EXPECT_EQ(SelectFormat(Premium, AudioQuality::Normal)->Itag, 140);
    EXPECT_EQ(SelectFormat(Premium, AudioQuality::High)->Itag, 141);
    EXPECT_EQ(SelectFormat(Premium, AudioQuality::Low)->Itag, 140) << "no 139 offered";
    EXPECT_EQ(SelectFormat(Info.AudioFormats, AudioQuality::High)->Itag, 140) << "High falls back to 128k like Auto";
}

TEST(StreamParsing, MapsPlayabilityFailures) {
    const auto Map = [](const char* Status, const char* Reason) {
        PlayerInfo I;
        I.Status = Status;
        I.Reason = Reason;
        return MapPlayability(I)->Code;
    };
    EXPECT_EQ(Map("UNPLAYABLE", "The uploader has not made this video available in your country"), ErrorCode::RegionRestricted);
    EXPECT_EQ(Map("LOGIN_REQUIRED", "Sign in to confirm you're not a bot"), ErrorCode::BotCheck);
    EXPECT_EQ(Map("LOGIN_REQUIRED", "Sign in to confirm your age"), ErrorCode::NotSignedIn);
    EXPECT_EQ(Map("ERROR", "Video unavailable"), ErrorCode::NotFound);
    EXPECT_EQ(Map("LIVE_STREAM_OFFLINE", ""), ErrorCode::Unplayable);
    EXPECT_EQ(ParsePlayerResponse(nlohmann::json::array()).Status, "ERROR");
    EXPECT_EQ(ParsePlayerResponse(nlohmann::json::object()).Status, "ERROR");
}

TEST(CipherSolver, PlayerIdValidation) {
    EXPECT_TRUE(CipherSolver::IsValidPlayerId("b485e332"));
    EXPECT_TRUE(CipherSolver::IsValidPlayerId("a_B-9"));
    EXPECT_TRUE(CipherSolver::IsValidPlayerId(std::string(32, 'a')));
    for (const char* Bad : {"", "..", "../x", "..\\x", "a/b", "a\\b", "C:x", "x.sts", "x:stream", "a b", "\xC3\xA9"}) {
        EXPECT_FALSE(CipherSolver::IsValidPlayerId(Bad)) << Bad;
    }
    EXPECT_FALSE(CipherSolver::IsValidPlayerId(std::string(33, 'a')));
    EXPECT_FALSE(CipherSolver::IsValidPlayerId(std::string_view("ab\0cd", 5)));
}

// M6: a poisoned context cache must not steer the .sts read (or the base.js download) outside
// the cache folder. The id is refused before any path is built, and the chain stops there, so
// this test makes no network request.
TEST(StreamResolver, RefusesTraversalPlayerIdBeforeTouchingDisk) {
    const auto Root = Testing::TestTempDir(std::format("ytm-sts-traversal-{}", std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto Cache = Root / "cache" / "player";
    std::filesystem::create_directories(Cache);
    {
        // A file the traversal id would have read: <cache>/../planted.sts.
        std::ofstream Planted(Root / "cache" / "planted.sts");
        Planted << 12345;
    }
    const auto ContextFile = Root / "context.json";
    {
        const nlohmann::json Context = {{"client_version", "1.20261126.01.00"},
                                        {"player_id", "..\\planted"},
                                        {"player_js_url", "/s/player/x/base.js"},
                                        {"logged_in", false},
                                        {"fetched_at", std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count()}};
        std::ofstream Out(ContextFile, std::ios::binary);
        Out << Context.dump();
    }
    HttpClient Http(DefaultUserAgent);
    ContextBootstrap Bootstrap(Http, ContextFile, std::chrono::hours(1));
    InnerTubeClient Client(Http, Bootstrap);
    JsSandbox Box(JsSandbox::DefaultExePath());
    CipherSolver Solver(Box, CipherSolver::DefaultSolverDir(), Cache);
    StreamResolver Resolver(Http, Client, Solver, Cache);

    const auto Stream = Resolver.Resolve("dQw4w9WgXcQ");
    ASSERT_FALSE(Stream);
    EXPECT_EQ(Stream.error().Code, ErrorCode::InvalidArgument);
    EXPECT_EQ(Stream.error().Message, "bad player id");
    std::error_code Ec;
    std::filesystem::remove_all(Root, Ec);
}

// End to end against YouTube: resolve, then fetch the first 64 KB of the stream. This is
// what answers "is a PoToken needed?": a 200/206 with MP4 bytes means no.
TEST(StreamResolver, LIVE_ResolvesAndStreamAnswers) {
    HttpClient Http(DefaultUserAgent);
    ContextBootstrap Bootstrap(Http, Testing::TestTempDir("ytm-resolver-context.json"), std::chrono::seconds(0));
    InnerTubeClient Client(Http, Bootstrap);
    const auto BoxDir = JsSandbox::DefaultExePath().parent_path().parent_path() / "jsbox";
    JsSandbox Box(BoxDir / "ytm-jsbox.exe");
    const auto Cache = Testing::TestTempDir("ytm-resolver-cache");
    CipherSolver Solver(Box, BoxDir / "ejs", Cache);
    StreamResolver Resolver(Http, Client, Solver, Cache);

    for (const char* VideoId : {"dQw4w9WgXcQ", "kJQP7kiw5Fk"}) {
        auto Stream = Resolver.Resolve(VideoId);
        ASSERT_TRUE(Stream) << VideoId << ": " << Stream.error().ToString();
        EXPECT_EQ(Stream->Itag, 140);
        EXPECT_GT(Stream->ContentLength, 1'000'000u);
        EXPECT_GT(Stream->ExpiresAtUnix, 0);
        // 3.1.3: tracking URLs present and acceptable to SendStatsPing (session-bearing).
        EXPECT_TRUE(InnerTubeClient::IsAllowedStatsUrl(Stream->Tracking.PlaybackUrl)) << Stream->Tracking.PlaybackUrl.substr(0, 40);
        EXPECT_TRUE(InnerTubeClient::IsAllowedStatsUrl(Stream->Tracking.WatchtimeUrl)) << Stream->Tracking.WatchtimeUrl.substr(0, 40);
        EXPECT_GT(Stream->LengthSeconds, 100);
        auto Head = Http.Send(HttpRequest{.Url = Stream->Url + "&range=0-65535", .MaxResponseBytes = 1024 * 1024});
        ASSERT_TRUE(Head) << Head.error().ToString();
        std::printf("[%s] itag %d, %llu bytes, GET range -> HTTP %ld, %zu bytes, ftyp=%s\n", VideoId, Stream->Itag,
                    static_cast<unsigned long long>(Stream->ContentLength), Head->Status, Head->Body.size(),
                    Head->Body.size() > 8 && Head->Body.substr(4, 4) == "ftyp" ? "yes" : "no");
        EXPECT_TRUE(Head->Status == 200 || Head->Status == 206);
        EXPECT_EQ(Head->Body.size(), 65536u);
        EXPECT_EQ(Head->Body.substr(4, 4), "ftyp");
    }
    EXPECT_EQ(Resolver.Resolve("not-an-id").error().Code, ErrorCode::InvalidArgument);
}

// Spike (3.3): how far into a stream will googlevideo serve bytes without a PoToken?
// Probes 64 KB windows at increasing offsets of a track longer than 4 MB and prints the status.
TEST(StreamResolver, LIVE_SPIKE_RangeReachabilityWithoutPoToken) {
    HttpClient Http(DefaultUserAgent);
    ContextBootstrap Bootstrap(Http, Testing::TestTempDir("ytm-resolver-context.json"), std::chrono::seconds(0));
    InnerTubeClient Client(Http, Bootstrap);
    const auto BoxDir = JsSandbox::DefaultExePath().parent_path().parent_path() / "jsbox";
    JsSandbox Box(BoxDir / "ytm-jsbox.exe");
    const auto Cache = Testing::TestTempDir("ytm-resolver-cache");
    CipherSolver Solver(Box, BoxDir / "ejs", Cache);
    StreamResolver Resolver(Http, Client, Solver, Cache);

    for (const char* VideoId : {"dQw4w9WgXcQ", "kJQP7kiw5Fk"}) {
        auto Stream = Resolver.Resolve(VideoId);
        ASSERT_TRUE(Stream) << Stream.error().ToString();
        std::printf("[%s] %llu bytes via %s\n", VideoId, static_cast<unsigned long long>(Stream->ContentLength), Stream->ClientName.c_str());
        {
            // Parameter names, plus values of the short flag-like ones (no signatures/ids).
            std::string Keys;
            const auto Query = StreamParsing::ParseQuery(Stream->Url.substr(Stream->Url.find('?') + 1));
            for (const auto& [K, V] : Query) {
                Keys += K;
                if (V.size() <= 12 && K != "n" && K != "sig" && K != "signature" && K != "ip" && K != "id") {
                    Keys += "=" + V;
                }
                Keys += " ";
            }
            std::printf("  params: %s\n", Keys.c_str());
        }
        for (const std::uint64_t Offset : {0ull, 524288ull, 1048576ull, 1310720ull, 1572864ull, 1835008ull, 2097152ull, 2621440ull, 3145728ull}) {
            if (Offset + 65536 > Stream->ContentLength) {
                continue;
            }
            auto R = Http.Send(HttpRequest{.Url = std::format("{}&range={}-{}", Stream->Url, Offset, Offset + 65535), .MaxResponseBytes = 1024 * 1024});
            std::printf("  offset %8llu: %s\n", static_cast<unsigned long long>(Offset),
                        R ? std::format("HTTP {} ({} bytes)", R->Status, R->Body.size()).c_str() : R.error().ToString().c_str());
        }
        if (Stream->ClientName == "ANDROID_VR") {
            HttpRequest WithUa{.Url = std::format("{}&range={}-{}", Stream->Url, 2097152, 2097152 + 65535), .MaxResponseBytes = 1024 * 1024};
            WithUa.Headers["User-Agent"] = ClientProfiles::AndroidVr().UserAgent;
            auto R = Http.Send(WithUa);
            std::printf("  offset  2097152 with client UA: %s\n", R ? std::format("HTTP {}", R->Status).c_str() : R.error().ToString().c_str());
        }
    }
}

// Seen live 2026-11-26: pings without c=WEB_REMIX are credited to YouTube's watch history,
// not YouTube Music's. The /player baseUrls carry no client identity (ns=yt).
TEST(StreamParsing, StatsPingsAreAttributedToTheResolvingClient) {
    PlaybackTracking Tracking;
    Tracking.PlaybackUrl = "https://s.youtube.com/api/stats/playback?ns=yt&el=detailpage&docid=abc";
    Tracking.WatchtimeUrl = "https://s.youtube.com/api/stats/watchtime?ns=yt&docid=abc&c=WEB";
    const PlaybackTracking Out = StreamParsing::AttributeTracking(Tracking, "WEB_REMIX", "1.20261124.13.00");
    for (const std::string& Url : {Out.PlaybackUrl, Out.WatchtimeUrl}) {
        EXPECT_EQ(StreamParsing::GetQueryParam(Url, "c"), "WEB_REMIX") << Url;
        EXPECT_EQ(StreamParsing::GetQueryParam(Url, "cver"), "1.20261124.13.00");
        EXPECT_EQ(StreamParsing::GetQueryParam(Url, "cplayer"), "UNIPLAYER");
        EXPECT_EQ(StreamParsing::GetQueryParam(Url, "docid"), "abc") << "original parameters kept";
    }
    EXPECT_EQ(Out.WatchtimeUrl.find("c=WEB&"), std::string::npos) << "an existing c= is replaced, not duplicated";
    const PlaybackTracking Empty = StreamParsing::AttributeTracking({}, "WEB_REMIX", "");
    EXPECT_TRUE(Empty.PlaybackUrl.empty());
    EXPECT_TRUE(Empty.WatchtimeUrl.empty());
    const PlaybackTracking NoVersion = StreamParsing::AttributeTracking(Tracking, "ANDROID_VR", "");
    EXPECT_TRUE(StreamParsing::GetQueryParam(NoVersion.PlaybackUrl, "cver").empty());
}
