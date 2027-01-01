#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "engine/Public/Playback/FallbackView.h"

// The fallback player in a platform WebView (ADR-0349): the inbound gate (FallbackViewHost) and
// the driver Android's FallbackBackend forwards to, against a fake view. The Android self-test
// drives the same code from a real WebView with a local fake watch page.

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    class FakeView final : public IFallbackView {
    public:
        FallbackViewOpen OpenResult = FallbackViewOpen::Opened;
        int Opens = 0;
        int Closes = 0;
        std::vector<std::string> Navigations;
        std::vector<std::string> Posts;

        FallbackViewOpen Open() override {
            ++Opens;
            return OpenResult;
        }
        void Navigate(const std::string& Url) override { Navigations.push_back(Url); }
        void PostToPage(const std::string& Json) override { Posts.push_back(Json); }
        void Close() override { ++Closes; }

        bool Posted(const std::string& Json) const { return std::ranges::find(Posts, Json) != Posts.end(); }
    };

    constexpr const char* Origin = "https://music.youtube.com";
    constexpr const char* VideoId = "dQw4w9WgXcQ";

    std::string StateMessage(const char* State, const char* Id = VideoId, const bool bAd = false, const int PositionMs = 1500) {
        return std::string(R"({"type":"state","state":")") + State + R"(","positionMs":)" + std::to_string(PositionMs) +
               R"(,"durationMs":213000,"ad":)" + (bAd ? "true" : "false") + R"(,"videoId":")" + Id + R"("})";
    }

    struct Rig {
        FallbackViewHost Host;
        std::shared_ptr<FakeView> View = std::make_shared<FakeView>();
        std::unique_ptr<WebViewFallbackDriver> Driver;
        std::mutex StatesMutex;
        std::vector<PlayerState> States;

        Rig() {
            Host.SetView(View);
            Host.SetForeground(true);
            Driver = std::make_unique<WebViewFallbackDriver>(Host);
            Driver->SetStateCallback([this](const PlayerState S) {
                std::scoped_lock Lock(StatesMutex);
                States.push_back(S);
            });
        }
    };
} // namespace

TEST(FallbackViewHost, AcceptsOnlyTheMainFrameOfMusicYouTube) {
    EXPECT_TRUE(FallbackViewHost::IsAllowedSource("https://music.youtube.com", true));
    for (const char* Bad : {"https://music.youtube.com:443", "http://music.youtube.com", "https://www.youtube.com", "https://music.youtube.com.evil.example",
                            "https://evil.example", "null", "", "https://music.youtube.com/"}) {
        EXPECT_FALSE(FallbackViewHost::IsAllowedSource(Bad, true)) << Bad;
    }
    EXPECT_FALSE(FallbackViewHost::IsAllowedSource("https://music.youtube.com", false)) << "an iframe on the page";
}

TEST(FallbackViewHost, WatchUrlTakesOnlyAVideoId) {
    EXPECT_EQ(FallbackViewHost::WatchUrl(VideoId), "https://music.youtube.com/watch?v=dQw4w9WgXcQ");
    for (const char* Bad : {"", "short", "dQw4w9WgXcQx", "dQw4w9WgXc&", "../../evil", "dQw4w9WgX%Q", "dQw4w9WgXc\n"}) {
        EXPECT_EQ(FallbackViewHost::WatchUrl(Bad), "") << Bad;
    }
}

TEST(FallbackViewHost, DropsMessagesFromOtherSourcesAndShapesAndCountsThem) {
    FallbackViewHost Host;
    int Delivered = 0;
    Host.SetSinks([&](const FallbackProtocol::PageEvent&) { ++Delivered; }, nullptr);
    EXPECT_TRUE(Host.OnPageMessage(Origin, true, StateMessage("playing")));
    EXPECT_FALSE(Host.OnPageMessage("https://www.youtube.com", true, StateMessage("playing")));
    EXPECT_FALSE(Host.OnPageMessage(Origin, false, StateMessage("playing")));
    EXPECT_FALSE(Host.OnPageMessage(Origin, true, R"({"type":"state","state":"playing"})"));
    EXPECT_FALSE(Host.OnPageMessage(Origin, true, "not json"));
    EXPECT_FALSE(Host.OnPageMessage(Origin, true, StateMessage("playing").append(" trailing")));
    EXPECT_EQ(Delivered, 1);
    const auto Stats = Host.GetStats();
    EXPECT_EQ(Stats.Accepted, 1U);
    EXPECT_EQ(Stats.RejectedSource, 2U);
    EXPECT_EQ(Stats.RejectedShape, 3U);
}

TEST(WebViewFallbackDriver, StartNeedsAViewAndTheForeground) {
    FallbackViewHost Host;
    {
        WebViewFallbackDriver Driver(Host);
        EXPECT_EQ(Driver.Start().error().Code, ErrorCode::InvalidState) << "no view";
    }
    auto View = std::make_shared<FakeView>();
    Host.SetView(View);
    {
        WebViewFallbackDriver Driver(Host);
        EXPECT_EQ(Driver.Start().error().Code, ErrorCode::InvalidState) << "app in the background";
        EXPECT_EQ(View->Opens, 0);
    }
    Host.SetForeground(true);
    View->OpenResult = FallbackViewOpen::Outdated;
    {
        WebViewFallbackDriver Driver(Host);
        EXPECT_EQ(Driver.Start().error().Code, ErrorCode::WebViewOutdated) << "the WebView lacks the features";
        EXPECT_EQ(Driver.Load(VideoId).error().Code, ErrorCode::InvalidState);
    }
    View->OpenResult = FallbackViewOpen::Unavailable;
    {
        WebViewFallbackDriver Driver(Host);
        EXPECT_EQ(Driver.Start().error().Code, ErrorCode::InvalidState) << "the activity went away meanwhile";
    }
    EXPECT_EQ(View->Closes, 0) << "never started, nothing to close";
    View->OpenResult = FallbackViewOpen::Opened;
    {
        WebViewFallbackDriver Driver(Host);
        EXPECT_TRUE(Driver.Start());
    }
    EXPECT_EQ(View->Closes, 1) << "the driver closes the view it opened";
}

TEST(WebViewFallbackDriver, LoadNavigatesToTheWatchPageAndFollowsThePage) {
    Rig R;
    ASSERT_TRUE(R.Driver->Start());
    EXPECT_EQ(R.Driver->Load("bad id").error().Code, ErrorCode::InvalidArgument);
    EXPECT_TRUE(R.View->Navigations.empty());
    ASSERT_TRUE(R.Driver->Load(VideoId));
    ASSERT_EQ(R.View->Navigations.size(), 1U);
    EXPECT_EQ(R.View->Navigations[0], "https://music.youtube.com/watch?v=dQw4w9WgXcQ");
    EXPECT_EQ(R.Driver->GetState(), PlayerState::Buffering);

    R.Driver->Play();
    EXPECT_TRUE(R.View->Posted(R"({"cmd":"play"})"));
    ASSERT_TRUE(R.Host.OnPageMessage(Origin, true, StateMessage("playing", VideoId, false, 4000)));
    EXPECT_EQ(R.Driver->GetState(), PlayerState::Playing);
    EXPECT_EQ(R.Driver->GetPosition(), 4000ms);
    EXPECT_EQ(R.Driver->GetDuration(), 213000ms);

    ASSERT_TRUE(R.Host.OnPageMessage(Origin, true, StateMessage("playing", VideoId, true)));
    EXPECT_TRUE(R.Driver->IsPlayingAd()) << "free accounts: YouTube's ads play in the foreground";

    R.View->Posts.clear();
    R.Driver->Seek(30s);
    R.Driver->SetVolume(0.5f);
    R.Driver->Pause();
    EXPECT_TRUE(R.View->Posted(R"({"cmd":"seek","ms":30000})"));
    EXPECT_TRUE(R.View->Posted(R"({"cmd":"pause"})"));
    EXPECT_TRUE(std::ranges::any_of(R.View->Posts, [](const std::string& P) { return P.starts_with(R"({"cmd":"volume","value":)"); }));

    // A hostile frame can't move the player.
    EXPECT_FALSE(R.Host.OnPageMessage("https://evil.example", true, StateMessage("ended")));
    EXPECT_NE(R.Driver->GetState(), PlayerState::Ended);

    R.Driver->Stop();
    EXPECT_EQ(R.Driver->GetState(), PlayerState::Idle);
}

TEST(WebViewFallbackDriver, ThePageMovingToAnotherTrackEndsOurs) {
    Rig R;
    ASSERT_TRUE(R.Driver->Start());
    ASSERT_TRUE(R.Driver->Load(VideoId));
    R.Driver->Play();
    ASSERT_TRUE(R.Host.OnPageMessage(Origin, true, StateMessage("playing")));
    R.View->Posts.clear();
    ASSERT_TRUE(R.Host.OnPageMessage(Origin, true, StateMessage("playing", "AAAAAAAAAAA")));
    EXPECT_EQ(R.Driver->GetState(), PlayerState::Ended);
    EXPECT_TRUE(R.View->Posted(R"({"cmd":"pause"})")) << "hold YouTube's own autoplay";
}

TEST(WebViewFallbackDriver, PlaysOnlyInTheForeground) {
    Rig R;
    ASSERT_TRUE(R.Driver->Start());
    ASSERT_TRUE(R.Driver->Load(VideoId));
    R.Driver->Play();
    ASSERT_TRUE(R.Host.OnPageMessage(Origin, true, StateMessage("playing")));
    ASSERT_EQ(R.Driver->GetState(), PlayerState::Playing);

    // The app goes to the background: the page is paused and the engine sees Paused.
    R.View->Posts.clear();
    R.Host.SetForeground(false);
    EXPECT_EQ(R.Driver->GetState(), PlayerState::Paused);
    EXPECT_TRUE(R.View->Posted(R"({"cmd":"pause"})"));

    // A media button while in the background: refused, nothing is sent to the page.
    R.View->Posts.clear();
    R.Driver->Play();
    EXPECT_FALSE(R.View->Posted(R"({"cmd":"play"})"));
    EXPECT_EQ(R.Driver->GetState(), PlayerState::Paused);

    // The page starts on its own in the background: held.
    ASSERT_TRUE(R.Host.OnPageMessage(Origin, true, StateMessage("playing")));
    EXPECT_EQ(R.Driver->GetState(), PlayerState::Paused);
    EXPECT_TRUE(R.View->Posted(R"({"cmd":"pause"})"));

    // Back in the foreground: nothing resumes by itself; Play works again.
    R.View->Posts.clear();
    R.Host.SetForeground(true);
    EXPECT_TRUE(R.View->Posts.empty());
    R.Driver->Play();
    EXPECT_TRUE(R.View->Posted(R"({"cmd":"play"})"));
}

TEST(WebViewFallbackDriver, StartInTheBackgroundIsRefusedAndADestroyedDriverDetaches) {
    Rig R;
    R.Host.SetForeground(false);
    EXPECT_EQ(R.Driver->Start().error().Code, ErrorCode::InvalidState);
    R.Host.SetForeground(true);
    ASSERT_TRUE(R.Driver->Start());
    R.Driver.reset();
    EXPECT_EQ(R.View->Closes, 1);
    // Messages after the backend is gone are still validated but reach no one.
    EXPECT_TRUE(R.Host.OnPageMessage(Origin, true, StateMessage("playing")));
    R.Host.SetForeground(false);
}
