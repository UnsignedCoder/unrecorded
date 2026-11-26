#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <thread>

#include "engine/Public/Playback/FallbackBackend.h"

using namespace unsignedhx;
using namespace unsignedhx::FallbackProtocol;
using namespace std::chrono_literals;

TEST(FallbackProtocol, AcceptsOnlyTheFixedMessageShape) {
    const auto Ok = ParsePageMessage(R"({"type":"state","state":"playing","positionMs":1500,"durationMs":213000,"ad":false,"videoId":"dQw4w9WgXcQ"})");
    ASSERT_TRUE(Ok);
    EXPECT_EQ(Ok->State, PlayerState::Playing);
    EXPECT_EQ(Ok->Position.count(), 1500);
    EXPECT_EQ(Ok->Duration.count(), 213000);
    EXPECT_FALSE(Ok->bAd);
    EXPECT_EQ(Ok->VideoId, "dQw4w9WgXcQ");
    EXPECT_TRUE(ParsePageMessage(R"({"type":"state","state":"ended","positionMs":0,"durationMs":0,"ad":true,"videoId":""})"));

    for (const char* Bad : {
             R"({"type":"state","state":"playing","positionMs":1,"durationMs":1,"ad":false})",                                  // missing key
             R"({"type":"state","state":"playing","positionMs":1,"durationMs":1,"ad":false,"videoId":"x","extra":1})",           // extra key
             R"({"type":"other","state":"playing","positionMs":1,"durationMs":1,"ad":false,"videoId":""})",                      // wrong type
             R"({"type":"state","state":"rooted","positionMs":1,"durationMs":1,"ad":false,"videoId":""})",                       // unknown state
             R"({"type":"state","state":"playing","positionMs":-1,"durationMs":1,"ad":false,"videoId":""})",                     // negative
             R"({"type":"state","state":"playing","positionMs":1.5,"durationMs":1,"ad":false,"videoId":""})",                    // not integer
             R"({"type":"state","state":"playing","positionMs":99999999999,"durationMs":1,"ad":false,"videoId":""})",            // > 24 h
             R"({"type":"state","state":"playing","positionMs":1,"durationMs":1,"ad":"no","videoId":""})",                       // ad not bool
             R"({"type":"state","state":"playing","positionMs":1,"durationMs":1,"ad":false,"videoId":"../../etc/passwd"})",      // bad id
             R"({"type":"state","state":{"x":1},"positionMs":1,"durationMs":1,"ad":false,"videoId":""})",                        // nested
             R"(["state"])", "not json", ""}) {
        EXPECT_FALSE(ParsePageMessage(Bad)) << Bad;
    }
}

TEST(FallbackProtocol, RequestAndNavigationAllowlists) {
    EXPECT_TRUE(IsAllowedRequest(L"https://music.youtube.com/youtubei/v1/player"));
    EXPECT_TRUE(IsAllowedRequest(L"https://rr3---sn-abc.googlevideo.com/videoplayback?x=1"));
    EXPECT_TRUE(IsAllowedRequest(L"https://i.ytimg.com/vi/x/hq.jpg"));
    EXPECT_TRUE(IsAllowedRequest(L"https://yt3.ggpht.com/a")); EXPECT_TRUE(IsAllowedRequest(L"https://lh3.googleusercontent.com/a"));
    EXPECT_TRUE(IsAllowedRequest(L"HTTPS://WWW.GSTATIC.COM/x.js"));
    EXPECT_TRUE(IsAllowedRequest(L"https://jnn-pa.googleapis.com/$rpc/x"));
    EXPECT_TRUE(IsAllowedRequest(L"https://googleads.g.doubleclick.net/pagead/x"));
    EXPECT_TRUE(IsAllowedRequest(L"https://tpc.googlesyndication.com/x"));
    EXPECT_TRUE(IsAllowedRequest(L"https://www.google.com.ng/pagead/1p-conversion"));
    EXPECT_TRUE(IsAllowedRequest(L"https://www.google.de/x"));
    EXPECT_TRUE(IsAllowedRequest(L"https://google.co.uk/x"));
    EXPECT_FALSE(IsAllowedRequest(L"https://google.evil.ng/x"));
    EXPECT_FALSE(IsAllowedRequest(L"https://google.com.evil/x"));
    EXPECT_FALSE(IsAllowedRequest(L"https://www.googletagmanager.com/gtm.js")); // analytics stays blocked
    EXPECT_FALSE(IsAllowedRequest(L"http://music.youtube.com/"));               // not https
    EXPECT_FALSE(IsAllowedRequest(L"https://evil.example/youtube.com"));        // path trick
    EXPECT_FALSE(IsAllowedRequest(L"https://youtube.com.evil.example/"));       // suffix trick
    EXPECT_FALSE(IsAllowedRequest(L"https://notyoutube.com/"));                 // label trick
    EXPECT_FALSE(IsAllowedRequest(L"https://music.youtube.com@evil.example/"));  // userinfo trick
    EXPECT_FALSE(IsAllowedRequest(L"https://evil.example\\@music.youtube.com/"));
    EXPECT_FALSE(IsAllowedRequest(L"wss://music.youtube.com/"));
    EXPECT_FALSE(IsAllowedRequest(L"file:///C:/Windows/win.ini"));

    EXPECT_TRUE(IsAllowedNavigation(L"https://music.youtube.com/watch?v=dQw4w9WgXcQ"));
    EXPECT_TRUE(IsAllowedNavigation(L"https://consent.youtube.com/m?continue=x"));
    EXPECT_TRUE(IsAllowedNavigation(L"about:blank"));
    EXPECT_FALSE(IsAllowedNavigation(L"https://www.youtube.com/watch?v=dQw4w9WgXcQ")); // only YTM itself
    EXPECT_FALSE(IsAllowedNavigation(L"https://example.com/"));
    EXPECT_FALSE(IsAllowedNavigation(L"javascript:alert(1)"));
}

TEST(FallbackProtocol, ControllerScriptIsScopedToTheTopLevelYtmDocument) {
    const std::wstring_view Script = ControllerScript();
    EXPECT_NE(Script.find(L"window.top !== window"), std::wstring_view::npos);
    EXPECT_NE(Script.find(L"location.hostname !== 'music.youtube.com'"), std::wstring_view::npos);
    EXPECT_EQ(Script.find(L"eval("), std::wstring_view::npos);
    EXPECT_EQ(Script.find(L"innerHTML"), std::wstring_view::npos);
}

TEST(FallbackBackend, RejectsBadIdsAndCommandsBeforeStart) {
    FallbackBackend Backend(FallbackOptions{.ProfileDirectory = std::filesystem::temp_directory_path() / "ytm-fallback-unused"});
    EXPECT_EQ(Backend.Load("not-an-id").error().Code, ErrorCode::InvalidArgument);
    EXPECT_EQ(Backend.Load("dQw4w9WgXcQ").error().Code, ErrorCode::InvalidState);
    Backend.Play(); // no window yet: must be a harmless no-op
    EXPECT_EQ(Backend.GetState(), PlayerState::Idle);
    EXPECT_FALSE(Backend.SupportsRateControl());
}

// The real thing: YouTube Music's own player in the hidden WebView2, muted.
TEST(FallbackBackend, LIVE_PlaysPausesAndSeeks) {
    FallbackBackend Backend(FallbackOptions{.ProfileDirectory = std::filesystem::temp_directory_path() / "ytm-fallback-profile"});
    ASSERT_TRUE(Backend.Start());
    std::atomic<int> Changes{0};
    Backend.SetStateCallback([&](PlayerState) { ++Changes; });
    Backend.SetVolume(0.0f);
    ASSERT_TRUE(Backend.Load("dQw4w9WgXcQ"));
    Backend.Play();

    const auto WaitFor = [&](auto Predicate, std::chrono::seconds Limit) {
        const auto Deadline = std::chrono::steady_clock::now() + Limit;
        while (!Predicate() && std::chrono::steady_clock::now() < Deadline) {
            std::this_thread::sleep_for(100ms);
        }
        return Predicate();
    };
    // Ads (free/signed-out) can play first; wait for the track itself to advance.
    ASSERT_TRUE(WaitFor([&] { return Backend.GetState() == PlayerState::Playing && !Backend.IsPlayingAd() && Backend.GetPosition() > 1500ms; }, 60s))
        << "state " << PlayerStateName(Backend.GetState()) << ", position " << Backend.GetPosition().count() << " ms, ad " << Backend.IsPlayingAd();
    EXPECT_GT(Backend.GetDuration().count(), 200'000);

    Backend.Seek(60'000ms);
    EXPECT_TRUE(WaitFor([&] { return Backend.GetPosition() >= 60'000ms && Backend.GetPosition() < 66'000ms; }, 15s)) << Backend.GetPosition().count();

    Backend.Pause();
    EXPECT_TRUE(WaitFor([&] { return Backend.GetState() == PlayerState::Paused; }, 10s)) << PlayerStateName(Backend.GetState());
    const auto Frozen = Backend.GetPosition();
    std::this_thread::sleep_for(1500ms);
    EXPECT_LT(Backend.GetPosition() - Frozen, 600ms);
    std::printf("fallback: duration %lld ms, position %lld ms, %d state changes\n", static_cast<long long>(Backend.GetDuration().count()),
                static_cast<long long>(Backend.GetPosition().count()), Changes.load());
    Backend.Stop();
    EXPECT_EQ(Backend.GetState(), PlayerState::Idle);
}

#include "engine/Public/Playback/BackendPolicy.h"

TEST(BackendPolicy, ChoosesTheBackendAtStartup) {
    EXPECT_EQ(ChooseBackend({.bSignedIn = false}).Choice, BackendChoice::Fallback);
    EXPECT_FALSE(ChooseBackend({.bSignedIn = false}).bShowBanner);
    const auto Free = ChooseBackend({.bSignedIn = true, .bPremium = false});
    EXPECT_EQ(Free.Choice, BackendChoice::Fallback);
    EXPECT_FALSE(Free.bShowBanner);
    EXPECT_EQ(ChooseBackend({.bSignedIn = true, .bPremium = true}).Choice, BackendChoice::Native);
    EXPECT_EQ(ChooseBackend({.bSignedIn = true}).Choice, BackendChoice::Native); // Premium unknown, canary fine
    const auto Broken = ChooseBackend({.bSignedIn = true, .bPremium = true, .CanaryError = Error{ErrorCode::NeedsFallback, "cut off"}});
    EXPECT_EQ(Broken.Choice, BackendChoice::Fallback);
    EXPECT_TRUE(Broken.bShowBanner);
    // A free account never goes native, even with a healthy canary (ads, doc §8.1).
    EXPECT_EQ(ChooseBackend({.bSignedIn = true, .bPremium = false, .CanaryError = std::nullopt}).Choice, BackendChoice::Fallback);
}

TEST(BackendPolicy, PerTrackRetryOnlyWhereYouTubesPlayerCouldSucceed) {
    EXPECT_TRUE(ShouldRetryOnFallback({ErrorCode::NeedsFallback, ""}));
    EXPECT_TRUE(ShouldRetryOnFallback({ErrorCode::BotCheck, ""}));
    EXPECT_TRUE(ShouldRetryOnFallback({ErrorCode::DecodeError, ""}));
    EXPECT_FALSE(ShouldRetryOnFallback({ErrorCode::RegionRestricted, ""}));
    EXPECT_FALSE(ShouldRetryOnFallback({ErrorCode::NotFound, ""}));
    EXPECT_FALSE(ShouldRetryOnFallback({ErrorCode::InvalidArgument, ""}));
    EXPECT_FALSE(ShouldRetryOnFallback({ErrorCode::Cancelled, ""}));
}
