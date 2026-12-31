#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <thread>

#include "engine/Public/Playback/FallbackBackend.h"
#include "engine/Public/Stream/JsSandbox.h"
#include "tests/common/TestTempDir.h"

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
    EXPECT_TRUE(IsAllowedRequest("https://music.youtube.com/youtubei/v1/player"));
    EXPECT_TRUE(IsAllowedRequest("https://rr3---sn-abc.googlevideo.com/videoplayback?x=1"));
    EXPECT_TRUE(IsAllowedRequest("https://i.ytimg.com/vi/x/hq.jpg"));
    EXPECT_TRUE(IsAllowedRequest("https://yt3.ggpht.com/a")); EXPECT_TRUE(IsAllowedRequest("https://lh3.googleusercontent.com/a"));
    EXPECT_TRUE(IsAllowedRequest("HTTPS://WWW.GSTATIC.COM/x.js"));
    EXPECT_TRUE(IsAllowedRequest("https://jnn-pa.googleapis.com/$rpc/x"));
    EXPECT_TRUE(IsAllowedRequest("https://googleads.g.doubleclick.net/pagead/x"));
    EXPECT_TRUE(IsAllowedRequest("https://tpc.googlesyndication.com/x"));
    EXPECT_TRUE(IsAllowedRequest("https://www.google.com.ng/pagead/1p-conversion"));
    EXPECT_TRUE(IsAllowedRequest("https://www.google.de/x"));
    EXPECT_TRUE(IsAllowedRequest("https://google.co.uk/x"));
    EXPECT_FALSE(IsAllowedRequest("https://google.evil.ng/x"));
    EXPECT_FALSE(IsAllowedRequest("https://google.com.evil/x"));
    EXPECT_FALSE(IsAllowedRequest("https://www.googletagmanager.com/gtm.js")); // analytics stays blocked
    EXPECT_FALSE(IsAllowedRequest("http://music.youtube.com/"));               // not https
    EXPECT_FALSE(IsAllowedRequest("https://evil.example/youtube.com"));        // path trick
    EXPECT_FALSE(IsAllowedRequest("https://youtube.com.evil.example/"));       // suffix trick
    EXPECT_FALSE(IsAllowedRequest("https://notyoutube.com/"));                 // label trick
    EXPECT_FALSE(IsAllowedRequest("https://music.youtube.com@evil.example/"));  // userinfo trick
    EXPECT_FALSE(IsAllowedRequest("https://evil.example\\@music.youtube.com/"));
    EXPECT_FALSE(IsAllowedRequest("wss://music.youtube.com/"));
    EXPECT_FALSE(IsAllowedRequest("file:///C:/Windows/win.ini"));
    // UTF-8 hosts are compared byte for byte: U+212A KELVIN SIGN is not folded to 'k'.
    EXPECT_FALSE(IsAllowedRequest("https://googleads.g.doubleclic\xE2\x84\xAA.net/x"));

    EXPECT_TRUE(IsAllowedNavigation("https://music.youtube.com/watch?v=dQw4w9WgXcQ"));
    EXPECT_TRUE(IsAllowedNavigation("https://consent.youtube.com/m?continue=x"));
    EXPECT_TRUE(IsAllowedNavigation("about:blank"));
    EXPECT_FALSE(IsAllowedNavigation("https://www.youtube.com/watch?v=dQw4w9WgXcQ")); // only YTM itself
    EXPECT_FALSE(IsAllowedNavigation("https://example.com/"));
    EXPECT_FALSE(IsAllowedNavigation("javascript:alert(1)"));
}

TEST(FallbackProtocol, ControllerScriptIsScopedToTheTopLevelYtmDocument) {
    const std::string_view Script = ControllerScript();
    EXPECT_NE(Script.find("window.top !== window"), std::string_view::npos);
    EXPECT_NE(Script.find("location.hostname !== 'music.youtube.com'"), std::string_view::npos);
    EXPECT_EQ(Script.find("eval("), std::string_view::npos);
    EXPECT_EQ(Script.find("innerHTML"), std::string_view::npos);
}

namespace {
    PageEvent Event(const PlayerState State, const bool bAd = false, std::string VideoId = "dQw4w9WgXcQ") {
        return PageEvent{.State = State, .Position = 1000ms, .Duration = 200'000ms, .bAd = bAd, .VideoId = std::move(VideoId)};
    }
} // namespace

// 1.0.1: mute did not hold on the fallback. The volume went to the page once per Load, and
// YouTube's own player reset it later (resume after a pause, ads, a new media element).
TEST(FallbackPageSync, ReassertsTheVolumeOnEveryPageStateChange) {
    PageSync Sync;
    EXPECT_FALSE(Sync.OnEvent(Event(PlayerState::Playing))) << "nothing loaded: page events are ignored";

    Sync.SetVolume(0.0f); // muted
    EXPECT_TRUE(Sync.IsMuted());
    Sync.SetWantPlaying(true);
    Sync.OnLoad("dQw4w9WgXcQ");

    auto A = Sync.OnEvent(Event(PlayerState::Paused)); // first event after the Load
    ASSERT_TRUE(A);
    ASSERT_TRUE(A->PageVolume);
    EXPECT_EQ(*A->PageVolume, 0.0f);
    EXPECT_TRUE(A->bSendPlay);

    A = Sync.OnEvent(Event(PlayerState::Playing)); // state change: re-assert
    ASSERT_TRUE(A && A->PageVolume);
    EXPECT_EQ(*A->PageVolume, 0.0f);
    EXPECT_FALSE(A->bSendPlay) << "play/pause is reconciled only once per Load";

    A = Sync.OnEvent(Event(PlayerState::Playing)); // a 500 ms position tick: nothing to send
    ASSERT_TRUE(A);
    EXPECT_FALSE(A->PageVolume);

    for (const PlayerState S : {PlayerState::Paused, PlayerState::Playing, PlayerState::Buffering, PlayerState::Playing}) {
        A = Sync.OnEvent(Event(S)); // pause and resume, a stall
        ASSERT_TRUE(A && A->PageVolume) << PlayerStateName(S);
        EXPECT_EQ(*A->PageVolume, 0.0f);
    }
    A = Sync.OnEvent(Event(PlayerState::Playing, /*bAd*/ true)); // an ad starts
    ASSERT_TRUE(A && A->PageVolume);
    A = Sync.OnEvent(Event(PlayerState::Playing, /*bAd*/ false)); // and ends
    ASSERT_TRUE(A && A->PageVolume);
    EXPECT_EQ(*A->PageVolume, 0.0f);

    Sync.SetVolume(0.5f); // unmuted: the next change sends the cubic page volume
    A = Sync.OnEvent(Event(PlayerState::Paused));
    ASSERT_TRUE(A && A->PageVolume);
    EXPECT_FLOAT_EQ(*A->PageVolume, 0.125f);
    EXPECT_FLOAT_EQ(PageVolume(2.0f), 1.0f);
    EXPECT_FLOAT_EQ(PageVolume(-1.0f), 0.0f);

    A = Sync.OnEvent(Event(PlayerState::Playing, false, "otherTrack1")); // YTM's autoplay
    ASSERT_TRUE(A);
    EXPECT_TRUE(A->bOtherTrack);
    EXPECT_FALSE(A->PageVolume);

    Sync.OnLoad("dQw4w9WgXcQ"); // a new Load re-sends even if the state looks the same
    A = Sync.OnEvent(Event(PlayerState::Paused));
    ASSERT_TRUE(A && A->PageVolume);
    Sync.OnStop();
    EXPECT_FALSE(Sync.HasTrack());
    EXPECT_FALSE(Sync.OnEvent(Event(PlayerState::Playing)));
}

TEST(FallbackPageSync, AnErrorEventKeepsTheLoadReconcilePending) {
    PageSync Sync;
    Sync.SetVolume(0.0f);
    Sync.OnLoad("dQw4w9WgXcQ");
    auto A = Sync.OnEvent(Event(PlayerState::Error));
    ASSERT_TRUE(A);
    EXPECT_FALSE(A->PageVolume);
    A = Sync.OnEvent(Event(PlayerState::Playing)); // want paused: pause it, and mute
    ASSERT_TRUE(A && A->PageVolume);
    EXPECT_TRUE(A->bSendPause);
}

namespace {
    std::filesystem::path BoxPath() {
        auto Here = JsSandbox::DefaultExePath().parent_path();
        return Here.parent_path() / "jsbox" / "ytm-jsbox.exe";
    }

    /**
     * A scripted page for the controller script in the QuickJS sandbox: a fake <video> whose
     * volume and muted setters fire `volumechange` on a change (as the DOM does), a fake
     * chrome.webview, and a MutationObserver the test triggers by hand.
     */
    constexpr const char* FakePage = R"JS(
var posted = [], listeners = {}, observerCb = null, haveVideo = false;
var vol = 1, mut = false;
var video = {
  paused: true, ended: false, readyState: 4, currentTime: 0, duration: 200, _l: {},
  get volume() { return vol; }, set volume(x) { if (x !== vol) { vol = x; this.fire('volumechange'); } },
  get muted() { return mut; }, set muted(x) { if (x !== mut) { mut = x; this.fire('volumechange'); } },
  addEventListener(e, f) { (this._l[e] = this._l[e] || []).push(f); },
  fire(e) { (this._l[e] || []).slice().forEach(function (f) { f(); }); },
  play() { this.paused = false; return { catch: function () {} }; },
  pause() { this.paused = true; },
};
var window = globalThis;
window.top = window;
var location = { hostname: 'music.youtube.com', search: '?v=dQw4w9WgXcQ' };
window.chrome = { webview: { postMessage: function (m) { posted.push(m); }, addEventListener: function (t, f) { listeners[t] = f; } } };
function URLSearchParams(s) { this.get = function (k) { var m = new RegExp('[?&]' + k + '=([^&]*)').exec(s); return m ? m[1] : null; }; }
var document = { querySelector: function (sel) { return sel === 'video' && haveVideo ? video : null; } };
function MutationObserver(cb) { observerCb = cb; this.observe = function () {}; }
)JS";

    constexpr const char* Scenario = R"JS(
function cmd(m) { listeners.message({ data: m }); }
function near(a, b) { return Math.abs(a - b) < 1e-6; }
function scenario() {
  var r = [];
  cmd({ cmd: 'volume', value: 0 });              // muted before the <video> exists
  haveVideo = true; observerCb();                // the element appears
  r.push(vol === 0 && mut === true);
  video.volume = 1; video.muted = false;         // YTM restores its own volume
  r.push(vol === 0 && mut === true);
  vol = 0.7; mut = false; video.fire('pause');   // a reset we never heard about, then a pause
  r.push(vol === 0 && mut === true);
  cmd({ cmd: 'volume', value: 0.3 });            // unmute
  r.push(near(vol, 0.3) && mut === false);
  var fights = 0, fighting = true;               // a page that keeps fighting: bounded
  video.addEventListener('volumechange', function () { if (fighting && fights++ < 1000) video.volume = 1; });
  video.volume = 1;
  r.push(fights > 1 && fights < 1000);
  fighting = false;
  cmd({ cmd: 'volume', value: 0.3 });            // a fresh command applies again
  r.push(near(vol, 0.3));
  cmd({ cmd: 'volume', value: 'loud' });         // malformed: ignored
  cmd({ cmd: 'volume', value: 5 });              // clamped
  r.push(vol === 1);
  return r.join(',');
}
)JS";
} // namespace

TEST(FallbackProtocol, ControllerScriptHoldsTheWantedVolumeAgainstThePage) {
    std::string Script;
    for (const char C : ControllerScript()) {
        ASSERT_LT(static_cast<unsigned char>(C), 128u) << "the controller script is ASCII";
        Script.push_back(C);
    }
    JsSandbox Box(BoxPath());
    const Result<void> Loaded = Box.Load(std::string(FakePage) + Script + Scenario);
    ASSERT_TRUE(Loaded) << Loaded.error().ToString();
    const Result<std::string> R = Box.Call("scenario", {});
    ASSERT_TRUE(R) << R.error().ToString();
    EXPECT_EQ(*R, "true,true,true,true,true,true,true");
}

// Android (ADR-0349): the same script talks through the WebView's web message listener object
// `unrecorded`, which carries strings. The page has no chrome.webview there.
TEST(FallbackProtocol, ControllerScriptUsesTheAndroidStringChannel) {
    constexpr const char* AndroidChannel = R"JS(
delete window.chrome;
var sent = [], onMessage = null;
window.unrecorded = { postMessage: function (s) { sent.push(s); }, addEventListener: function (t, f) { if (t === 'message') onMessage = f; } };
)JS";
    constexpr const char* AndroidScenario = R"JS(
function scenario() {
  var r = [];
  haveVideo = true; observerCb();                       // the element appears: one state report
  var last = sent[sent.length - 1];
  r.push(typeof last === 'string');
  var m = JSON.parse(last);
  r.push(m.type === 'state' && m.state === 'paused' && m.videoId === 'dQw4w9WgXcQ' && m.durationMs === 200000);
  onMessage({ data: '{"cmd":"play"}' });                // commands arrive as JSON strings
  r.push(video.paused === false);
  onMessage({ data: '{"cmd":"volume","value":0}' });
  r.push(vol === 0 && mut === true);
  onMessage({ data: 'not json' });                      // malformed: ignored, no throw
  onMessage({ data: { cmd: 'pause' } });                // not a string: ignored
  r.push(video.paused === false);
  onMessage({ data: '{"cmd":"pause"}' });
  r.push(video.paused === true);
  return r.join(',');
}
)JS";
    std::string Script(ControllerScript());
    JsSandbox Box(BoxPath());
    const Result<void> Loaded = Box.Load(std::string(FakePage) + AndroidChannel + Script + AndroidScenario);
    ASSERT_TRUE(Loaded) << Loaded.error().ToString();
    const Result<std::string> R = Box.Call("scenario", {});
    ASSERT_TRUE(R) << R.error().ToString();
    EXPECT_EQ(*R, "true,true,true,true,true,true");
}

TEST(FallbackBackend, RejectsBadIdsAndCommandsBeforeStart) {
    FallbackBackend Backend(FallbackOptions{.ProfileDirectory = Testing::TestTempDir("ytm-fallback-unused")});
    EXPECT_EQ(Backend.Load("not-an-id").error().Code, ErrorCode::InvalidArgument);
    EXPECT_EQ(Backend.Load("dQw4w9WgXcQ").error().Code, ErrorCode::InvalidState);
    Backend.Play(); // no window yet: must be a harmless no-op
    EXPECT_EQ(Backend.GetState(), PlayerState::Idle);
    EXPECT_FALSE(Backend.SupportsRateControl());
}

// The real thing: YouTube Music's own player in the hidden WebView2, muted.
TEST(FallbackBackend, LIVE_PlaysPausesAndSeeks) {
    FallbackBackend Backend(FallbackOptions{.ProfileDirectory = Testing::TestTempDir("ytm-fallback-profile")});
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
