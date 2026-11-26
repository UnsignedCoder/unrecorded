#include <gtest/gtest.h>

#include <mutex>
#include <regex>
#include <set>
#include <vector>

#include "engine/Public/InnerTube/InnerTubeClient.h"
#include "engine/Public/Playback/PlaybackReporter.h"

using namespace unsignedhx;
using namespace std::chrono_literals;
using StreamParsing::GetQueryParam;

namespace {
    const PlaybackTracking Tracking{
        .PlaybackUrl = "https://s.youtube.com/api/stats/playback?docid=dQw4w9WgXcQ&len=213&ns=yt",
        .WatchtimeUrl = "https://s.youtube.com/api/stats/watchtime?docid=dQw4w9WgXcQ&len=213&ns=yt",
    };

    /** Collects every ping the reporter sends. */
    struct Capture {
        std::mutex Mutex;
        std::vector<std::string> Urls;
        PlaybackReporter::SendFn Fn() {
            return [this](const std::string& Url) -> Result<void> {
                std::scoped_lock Lock(Mutex);
                Urls.push_back(Url);
                return {};
            };
        }
        std::vector<std::string> Watchtime() {
            std::scoped_lock Lock(Mutex);
            std::vector<std::string> Out;
            for (const auto& U : Urls) {
                if (U.find("/watchtime") != std::string::npos) { Out.push_back(U); }
            }
            return Out;
        }
    };
} // namespace

TEST(PlaybackPings, CpnIsSixteenUrlSafeCharsAndUnique) {
    static const std::regex Pattern("^[A-Za-z0-9_-]{16}$");
    std::set<std::string> Seen;
    for (int I = 0; I < 200; ++I) {
        const Result<std::string> Made = PlaybackPings::MakeCpn();
        ASSERT_TRUE(Made);
        const std::string Cpn = *Made;
        EXPECT_TRUE(std::regex_match(Cpn, Pattern)) << Cpn;
        Seen.insert(Cpn);
    }
    EXPECT_EQ(Seen.size(), 200u);
}

TEST(PlaybackPings, BuildsThePingQueries) {
    const std::string P = PlaybackPings::BuildPlaybackPing(Tracking.PlaybackUrl, "abcdefghijklmnop");
    EXPECT_EQ(GetQueryParam(P, "docid"), "dQw4w9WgXcQ"); // base parameters kept
    EXPECT_EQ(GetQueryParam(P, "ver"), "2");
    EXPECT_EQ(GetQueryParam(P, "cpn"), "abcdefghijklmnop");
    EXPECT_EQ(GetQueryParam(P, "el"), "detailpage");
    const std::string W = PlaybackPings::BuildWatchtimePing(Tracking.WatchtimeUrl, "abcdefghijklmnop", 10.0, 50.25, 213.0, true);
    EXPECT_EQ(GetQueryParam(W, "st"), "10.000");
    EXPECT_EQ(GetQueryParam(W, "et"), "50.250");
    EXPECT_EQ(GetQueryParam(W, "cmt"), "50.250");
    EXPECT_EQ(GetQueryParam(W, "len"), "213.000"); // replaced, not duplicated
    EXPECT_EQ(W.find("len=213&"), std::string::npos);
    EXPECT_EQ(GetQueryParam(W, "state"), "playing");
}

TEST(PlaybackReporter, ReportsHeardSegmentsAndSkipsSeekedOverAudio) {
    Capture Sent;
    PlaybackReporter Reporter(Sent.Fn());
    Reporter.Begin(Tracking, 213s);
    // Listen 0 -> 12 s (first flush after 10 s), seek to 100 s, listen to 105, pause, End.
    for (int S = 0; S <= 12; ++S) { Reporter.Update(std::chrono::seconds(S), true); }
    Reporter.Update(100s, true);
    for (int S = 101; S <= 105; ++S) { Reporter.Update(std::chrono::seconds(S), true); }
    Reporter.Update(105s, false);
    Reporter.End();
    Reporter.Flush();

    const auto W = Sent.Watchtime();
    ASSERT_EQ(W.size(), 3u);
    EXPECT_EQ(GetQueryParam(W[0], "st"), "0.000");
    EXPECT_EQ(GetQueryParam(W[0], "et"), "10.000");
    EXPECT_EQ(GetQueryParam(W[1], "st"), "10.000"); // flushed by the seek, up to where it was heard
    EXPECT_EQ(GetQueryParam(W[1], "et"), "12.000");
    EXPECT_EQ(GetQueryParam(W[2], "st"), "100.000"); // 12 -> 100 was never reported
    EXPECT_EQ(GetQueryParam(W[2], "et"), "105.000");
    EXPECT_EQ(GetQueryParam(W[2], "state"), "paused");
    // One playback ping, all pings share the play's cpn.
    std::scoped_lock Lock(Sent.Mutex);
    EXPECT_EQ(Sent.Urls.size(), 4u);
    EXPECT_NE(Sent.Urls[0].find("/playback"), std::string::npos);
    for (const auto& U : Sent.Urls) { EXPECT_EQ(GetQueryParam(U, "cpn"), GetQueryParam(Sent.Urls[0], "cpn")); }
    EXPECT_EQ(Reporter.GetSentCount(), 4);
}

TEST(PlaybackReporter, NewPlayGetsANewCpnAndNothingWithoutUrls) {
    Capture Sent;
    PlaybackReporter Reporter(Sent.Fn());
    Reporter.Begin(Tracking, 213s);
    Reporter.Begin(Tracking, 213s);
    Reporter.Begin(PlaybackTracking{}, 100s); // YouTube sent no tracking URLs
    Reporter.Update(30s, true);
    Reporter.End();
    Reporter.Flush();
    std::scoped_lock Lock(Sent.Mutex);
    ASSERT_EQ(Sent.Urls.size(), 2u);
    EXPECT_NE(GetQueryParam(Sent.Urls[0], "cpn"), GetQueryParam(Sent.Urls[1], "cpn"));
}

TEST(InnerTubeStats, OnlyYouTubeStatsUrlsMayCarryTheSession) {
    EXPECT_TRUE(InnerTubeClient::IsAllowedStatsUrl("https://s.youtube.com/api/stats/playback?docid=x"));
    EXPECT_TRUE(InnerTubeClient::IsAllowedStatsUrl("https://music.youtube.com/api/stats/watchtime?x=1"));
    EXPECT_FALSE(InnerTubeClient::IsAllowedStatsUrl("http://s.youtube.com/api/stats/playback"));
    EXPECT_FALSE(InnerTubeClient::IsAllowedStatsUrl("https://s.youtube.com.evil.example/api/stats/"));
    EXPECT_FALSE(InnerTubeClient::IsAllowedStatsUrl("https://s.youtube.com/youtubei/v1/player"));
    EXPECT_FALSE(InnerTubeClient::IsAllowedStatsUrl("https://evil.example/https://s.youtube.com/api/stats/"));
    EXPECT_FALSE(InnerTubeClient::IsAllowedStatsUrl("https://s.youtube.com/api/stats/x\\@evil.example"));
    EXPECT_FALSE(InnerTubeClient::IsAllowedStatsUrl("https://s.youtube.com/api/stats/x\r\nHost: evil"));
}
