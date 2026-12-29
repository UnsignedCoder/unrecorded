#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include "engine/Public/Auth/LoginWindow.h"
#include "engine/Public/DevTools/FixtureScrubber.h"
#include "engine/Public/InnerTube/AccountManager.h"
#include "engine/Public/InnerTube/ContextBootstrap.h"
#include "engine/Public/InnerTube/InnerTubeClient.h"
#include "engine/Public/Net/HttpClient.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;
using nlohmann::json;

namespace {
    // Shape mirrors the real page (recon 2026-11-25); values are fake.
    constexpr const char* FakePage = R"HTML(<html><script>
        ytcfg.set({"INNERTUBE_API_KEY":"AIzaFAKE","INNERTUBE_CLIENT_NAME":"WEB_REMIX","INNERTUBE_CLIENT_VERSION":"1.20261124.13.00",
                   "INNERTUBE_CONTEXT_CLIENT_NAME":67,"HL":"en-GB","GL":"NG","LOGGED_IN":true,"SESSION_INDEX":0});
        window.other = {"tricky":"ytcfg.set({ not json"};
        ytcfg.set({"VISITOR_DATA":"CgtWaXNpdG9y","IS_SUBSCRIBER":true,"DATASYNC_ID":"abc||",
                   "WEB_PLAYER_CONTEXT_CONFIGS":{"WEB_PLAYER_CONTEXT_CONFIG_ID_MUSIC_WATCH":{"jsUrl":"/s/player/b485e332/player_es6.vflset/en_GB/base.js","note":"a } brace in a string"}}});
        ytcfg.set("SINGLE_KEY", 1);
    </script></html>)HTML";
} // namespace

TEST(ContextBootstrap, ExtractsAndMergesEveryYtcfgBlock) {
    const auto Config = ContextBootstrap::ExtractYtcfg(FakePage);
    ASSERT_TRUE(Config) << Config.error().ToString();
    EXPECT_EQ(Config->ClientName, "WEB_REMIX");
    EXPECT_EQ(Config->ClientVersion, "1.20261124.13.00");
    EXPECT_EQ(Config->ClientNameId, 67);
    EXPECT_EQ(Config->Hl, "en-GB");
    EXPECT_EQ(Config->Gl, "NG");
    EXPECT_TRUE(Config->bLoggedIn);
    EXPECT_TRUE(Config->bIsSubscriber);
    EXPECT_EQ(Config->SessionIndex, "0") << "numeric SESSION_INDEX is normalised to a string";
    EXPECT_EQ(Config->VisitorData, "CgtWaXNpdG9y");
    EXPECT_EQ(Config->PlayerId, "b485e332");
}

// ADR-0238: unclosed markers once made every one scan to the end of the page (quadratic).
TEST(ContextBootstrap, ManyUnclosedYtcfgMarkersCostLinearTime) {
    std::string Page = R"(<script>ytcfg.set({"INNERTUBE_CLIENT_VERSION":"1.2"});</script>)";
    for (int Index = 0; Index < 200'000; ++Index) {
        Page += "ytcfg.set({";
    }
    const auto Started = std::chrono::steady_clock::now();
    const auto Config = ContextBootstrap::ExtractYtcfg(Page);
    const auto Elapsed = std::chrono::steady_clock::now() - Started;
    ASSERT_TRUE(Config) << Config.error().ToString();
    EXPECT_EQ(Config->ClientVersion, "1.2");
    // 64 capped scans of a 2 MiB page take well under a second; uncapped it ran for minutes.
    EXPECT_LT(Elapsed, std::chrono::seconds(10));
}

TEST(ContextBootstrap, MissingClientVersionIsParseError) {
    const auto Config = ContextBootstrap::ExtractYtcfg("<html>no config here</html>");
    ASSERT_FALSE(Config);
    EXPECT_EQ(Config.error().Code, ErrorCode::ParseError);
}

TEST(ContextBootstrap, ConfigJsonRoundTrip) {
    auto Config = ContextBootstrap::ExtractYtcfg(FakePage);
    ASSERT_TRUE(Config);
    Config->FetchedAtUnix = 123;
    const InnerTubeConfig Back = InnerTubeConfig::FromJson(Config->ToJson());
    EXPECT_EQ(Back.ClientVersion, Config->ClientVersion);
    EXPECT_EQ(Back.PlayerId, "b485e332");
    EXPECT_EQ(Back.FetchedAtUnix, 123);
    EXPECT_TRUE(Back.bIsSubscriber);
}

// ADR-0236: json::value() threw on a wrong type and nothing caught it.
TEST(ContextBootstrap, WrongTypedCachedFieldsReadAsMissing) {
    const json Damaged = {{"client_version", "1.2"}, {"client_name_id", "sixty-seven"}, {"fetched_at", "yesterday"},
                          {"authuser", json::array()},  {"logged_in", "yes"},          {"hl", json::object()}};
    InnerTubeConfig Config;
    ASSERT_NO_THROW(Config = InnerTubeConfig::FromJson(Damaged));
    EXPECT_EQ(Config.ClientVersion, "1.2");
    EXPECT_EQ(Config.ClientNameId, 67) << "default";
    EXPECT_EQ(Config.FetchedAtUnix, 0) << "stale, so it is refetched";
    EXPECT_EQ(Config.FetchedForAuthUser, 0);
    EXPECT_FALSE(Config.bLoggedIn);
    EXPECT_EQ(Config.Hl, InnerTubeConfig{}.Hl);

    const json Overflow = {{"client_name_id", 99999999999LL}, {"fetched_at", -5}, {"authuser", 1ULL << 40}};
    ASSERT_NO_THROW(Config = InnerTubeConfig::FromJson(Overflow));
    EXPECT_EQ(Config.ClientNameId, 67) << "out of int range reads as missing, not truncated";
    EXPECT_EQ(Config.FetchedAtUnix, 0);
    EXPECT_EQ(Config.FetchedForAuthUser, 0);
    EXPECT_EQ(InnerTubeConfig::FromJson(json{{"fetched_at", 4'102'444'800LL}}).FetchedAtUnix, 4'102'444'800LL) << "past 2038 is fine";

    // A fetch time from the future (clock ahead, damaged file) is stale, not fresh forever.
    constexpr std::int64_t Now = 1'800'000'000;
    EXPECT_TRUE(ContextBootstrap::IsWithinTtl(Now - 3600, Now, std::chrono::hours(24)));
    EXPECT_FALSE(ContextBootstrap::IsWithinTtl(Now - 90'000, Now, std::chrono::hours(24)));
    EXPECT_TRUE(ContextBootstrap::IsWithinTtl(Now + 60, Now, std::chrono::hours(24))) << "a little clock skew is fine";
    EXPECT_FALSE(ContextBootstrap::IsWithinTtl(Now + 86'400, Now, std::chrono::hours(24)));
    EXPECT_FALSE(ContextBootstrap::IsWithinTtl(9'000'000'000'000'000LL, Now, std::chrono::hours(24)));

    // The page's ytcfg is untrusted too.
    const auto Odd = ContextBootstrap::ExtractYtcfg(R"(<script>ytcfg.set({"INNERTUBE_CLIENT_VERSION":"1.2","INNERTUBE_CONTEXT_CLIENT_NAME":"67"});</script>)");
    ASSERT_TRUE(Odd);
    EXPECT_EQ(Odd->ClientNameId, 67);
}

// ADR-0236: only the endpoints that read are retried after they may have reached the server.
TEST(InnerTubeClient, OnlyReadEndpointsCountAsSafeToRepeat) {
    for (const char* Read : {"browse", "next", "search", "player", "music/get_queue", "music/get_search_suggestions", "account/account_menu", "account/accounts_list"}) {
        EXPECT_TRUE(InnerTubeClient::IsReadOnlyEndpoint(Read)) << Read;
    }
    for (const char* Write : {"playlist/create", "playlist/delete", "browse/edit_playlist", "like/like", "like/dislike", "like/removelike",
                              "subscription/subscribe", "subscription/unsubscribe", "feedback", "browse/", "Browse", "", "something/new"}) {
        EXPECT_FALSE(InnerTubeClient::IsReadOnlyEndpoint(Write)) << Write << " changes data (or is unknown): never repeated";
    }
}

TEST(InnerTubeClient, ContextHasClientIdentityAndNoSecrets) {
    const auto Config = ContextBootstrap::ExtractYtcfg(FakePage);
    ASSERT_TRUE(Config);
    const json Context = InnerTubeClient::BuildContext(*Config, "UA");
    EXPECT_EQ(Context["client"]["clientName"], "WEB_REMIX");
    EXPECT_EQ(Context["client"]["clientVersion"], "1.20261124.13.00");
    EXPECT_EQ(Context["client"]["visitorData"], "CgtWaXNpdG9y");
    EXPECT_EQ(Context["client"]["platform"], "DESKTOP");
    EXPECT_TRUE(Context["client"].contains("utcOffsetMinutes"));
    EXPECT_EQ(Context.dump().find("SAPISID"), std::string::npos);
}

TEST(InnerTubeClient, StatusMapping) {
    EXPECT_EQ(InnerTubeClient::MapStatus(200, ""), ErrorCode::None);
    EXPECT_EQ(InnerTubeClient::MapStatus(401, ""), ErrorCode::AuthExpired);
    EXPECT_EQ(InnerTubeClient::MapStatus(403, "Our systems have detected unusual traffic"), ErrorCode::BotCheck);
    EXPECT_EQ(InnerTubeClient::MapStatus(403, "{}"), ErrorCode::Forbidden);
    EXPECT_EQ(InnerTubeClient::MapStatus(404, ""), ErrorCode::NotFound);
    EXPECT_EQ(InnerTubeClient::MapStatus(429, ""), ErrorCode::RateLimited);
    EXPECT_EQ(InnerTubeClient::MapStatus(500, ""), ErrorCode::HttpError);
}

TEST(AccountManager, ParsesAccountMenu) {
    const json Menu = json::parse(R"({"actions":[{"openPopupAction":{"popup":{"multiPageMenuRenderer":{"header":{"activeAccountHeaderRenderer":{
        "accountName":{"runs":[{"text":"Test User"}]},"channelHandle":{"runs":[{"text":"@testuser"}]},
        "accountPhoto":{"thumbnails":[{"url":"https://example.invalid/s48.jpg"},{"url":"https://example.invalid/s88.jpg"}]}}}}}}}]})");
    const auto Info = AccountManager::ParseAccountMenu(Menu);
    ASSERT_TRUE(Info) << Info.error().ToString();
    EXPECT_EQ(Info->Name, "Test User");
    EXPECT_EQ(Info->Handle, "@testuser");
    EXPECT_EQ(Info->PhotoUrl, "https://example.invalid/s88.jpg");
}

TEST(AccountManager, UnknownShapeIsParseError) {
    EXPECT_FALSE(AccountManager::ParseAccountMenu(json::parse(R"({"actions":[]})")));
}

TEST(FixtureScrubber, RemovesIdentityEverywhereAndKeepsCatalogueData) {
    json Doc = json::parse(R"({
        "header":{"activeAccountHeaderRenderer":{"accountName":{"runs":[{"text":"Jane Q Listener"}]},"channelHandle":{"runs":[{"text":"@janeq"}]},
                  "accountPhoto":{"thumbnails":[{"url":"https://lh3.googleusercontent.com/real-face"}]}}},
        "responseContext":{"visitorData":"CgtSEALVISITOR"},
        "contents":[{"title":"Jane Q Listener's Mix"},{"title":"Song by Real Artist"},{"subtitle":"@janeq liked this"}],
        "debug":"Cookie: SAPISID=supersecret; other=1"})");
    FixtureScrubber Scrubber;
    Scrubber.Scrub(Doc);
    const std::string Out = Doc.dump();
    EXPECT_EQ(Out.find("Jane Q Listener"), std::string::npos) << Out;
    EXPECT_EQ(Out.find("@janeq"), std::string::npos) << Out;
    EXPECT_EQ(Out.find("real-face"), std::string::npos) << Out;
    EXPECT_EQ(Out.find("CgtSEALVISITOR"), std::string::npos) << Out;
    EXPECT_EQ(Out.find("supersecret"), std::string::npos) << Out;
    EXPECT_NE(Out.find("Song by Real Artist"), std::string::npos) << "public catalogue data is kept";
}

// Review batch 4: longest identity first, case ignored, the user's own channel id redacted while
// artist channel ids stay, and identity strings supplied by the caller are honoured.
TEST(FixtureScrubber, LongestFirstCaseInsensitiveAndOwnChannelId) {
    json Doc = json::parse(R"({
        "header":{"activeAccountHeaderRenderer":{"accountName":{"runs":[{"text":"Jane"}]},
                  "manageAccountTitle":{"runs":[{"text":"Your channel","navigationEndpoint":{"browseEndpoint":{"browseId":"UCownChannel123"}}}]}}},
        "contents":[{"title":"JANE Q LISTENER's Mix"},{"subtitle":"jane q listener"},{"note":"see UCownChannel123"},
                    {"artist":{"browseId":"UCpublicArtist9"},"title":"Song by Real Artist"}]})");
    FixtureScrubber Scrubber;
    Scrubber.AddIdentityString("Jane Q Listener");
    Scrubber.Scrub(Doc);
    const std::string Out = Doc.dump();
    EXPECT_EQ(Out.find("Q Listener"), std::string::npos) << "the full name goes before its prefix: " << Out;
    EXPECT_EQ(Out.find("q listener"), std::string::npos) << "case is ignored: " << Out;
    EXPECT_EQ(Out.find("LISTENER"), std::string::npos) << Out;
    EXPECT_EQ(Out.find("UCownChannel123"), std::string::npos) << "the account's own channel id: " << Out;
    EXPECT_NE(Out.find("UCpublicArtist9"), std::string::npos) << "artist channel ids are catalogue data";
    EXPECT_NE(Out.find("Song by Real Artist"), std::string::npos);
}

TEST(LoginWindow, NavigationAllowlist) {
    EXPECT_TRUE(IsAllowedLoginNavigation("https://accounts.google.com/ServiceLogin?x=1"));
    EXPECT_TRUE(IsAllowedLoginNavigation("https://music.youtube.com/"));
    EXPECT_TRUE(IsAllowedLoginNavigation("https://accounts.youtube.com/accounts/SetSID"));
    EXPECT_FALSE(IsAllowedLoginNavigation("http://accounts.google.com/")) << "plain http";
    EXPECT_FALSE(IsAllowedLoginNavigation("https://google.com.evil.example/"));
    EXPECT_FALSE(IsAllowedLoginNavigation("https://notyoutube.com/"));
    EXPECT_FALSE(IsAllowedLoginNavigation("https://accounts.google.com@evil.example/")) << "userinfo trick";
    // Google sets the session on the user's country domain after sign-in (seen live: .com.ng).
    EXPECT_TRUE(IsAllowedLoginNavigation("https://accounts.google.com.ng/accounts/SetSID?x=1"));
    EXPECT_TRUE(IsAllowedLoginNavigation("https://accounts.google.de/"));
    EXPECT_TRUE(IsAllowedLoginNavigation("https://www.google.co.uk/"));
    EXPECT_FALSE(IsAllowedLoginNavigation("https://accounts.google.com.ng.evil.example/"));
    EXPECT_FALSE(IsAllowedLoginNavigation("https://evil.google.com.ng/")) << "only accounts. and www.";
    EXPECT_FALSE(IsAllowedLoginNavigation("https://accounts.google.evil/")) << "country label is two letters";
    EXPECT_FALSE(IsAllowedLoginNavigation("https://accounts.google.co.uk.example/"));
    EXPECT_FALSE(IsAllowedLoginNavigation("javascript:alert(1)"));
    EXPECT_FALSE(IsAllowedLoginNavigation("file:///C:/Windows"));
    EXPECT_FALSE(IsAllowedLoginNavigation("https://evil.example\\@accounts.google.com/")) << "backslash in the authority";
    EXPECT_FALSE(IsAllowedLoginNavigation("https://accounts.google.\xE2\x84\xAA\xE2\x84\xAA/")) << "non-ASCII is never folded";
}

TEST(ContextBootstrap, LIVE_SignedOutPageYieldsConfig) {
    HttpClient Http(DefaultUserAgent);
    ContextBootstrap Bootstrap(Http, Testing::TestTempDir("ytm-live-context.json"), std::chrono::seconds(0));
    const auto Config = Bootstrap.Get(nullptr, true);
    ASSERT_TRUE(Config) << Config.error().ToString();
    EXPECT_EQ(Config->ClientName, "WEB_REMIX");
    EXPECT_TRUE(Config->ClientVersion.starts_with("1.")) << Config->ClientVersion;
    EXPECT_FALSE(Config->PlayerId.empty());
}
