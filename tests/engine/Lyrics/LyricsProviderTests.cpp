#include <gtest/gtest.h>

#include <fstream>
#include <vector>

#include "engine/Public/Core/Json.h"
#include "engine/Public/Lyrics/LrcParser.h"
#include "engine/Public/Lyrics/LrclibProvider.h"
#include "engine/Public/Lyrics/YtmPlainProvider.h"
#include "engine/Public/Lyrics/YtmTimedProvider.h"

using namespace unsignedhx;
using namespace unsignedhx::Lyrics;

namespace {
    std::string ReadFixture(const char* Name) {
        std::ifstream File(std::string(YTM_TEST_FIXTURES_DIR) + "/synthetic/" + Name, std::ios::binary);
        return {std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
    }

    TrackQuery ExampleQuery() {
        return TrackQuery{.VideoId = "abcdefghijk", .Title = "Example Song", .Artist = "Example Artist", .Album = "Example Album", .DurationMs = 214'000,
                          .LyricsBrowseId = "MPLYt_example1"};
    }

    /** A fake LRCLIB: records every request, answers by path. */
    struct FakeLrclib {
        std::vector<HttpRequest> Requests;
        long GetStatus = 200;
        std::string GetBody;
        long SearchStatus = 200;
        std::string SearchBody = "[]";

        LrclibProvider::SendFn Fn() {
            return [this](const HttpRequest& Request, const std::stop_token&) -> Result<HttpResponse> {
                Requests.push_back(Request);
                if (Request.Url.find("/api/get?") != std::string::npos) {
                    return HttpResponse{.Status = GetStatus, .Body = GetBody};
                }
                return HttpResponse{.Status = SearchStatus, .Body = SearchBody};
            };
        }
    };
} // namespace

// --- YTM timed (8.1.1) ---

TEST(YtmTimedLyrics, ParsesTheAndroidMusicFixture) {
    Result<nlohmann::json> Json = ParseJson(ReadFixture("lyrics_timed_android.json"));
    ASSERT_TRUE(Json);
    const std::optional<Document> Doc = ParseYtmTimedLyrics(*Json, 214'000);
    ASSERT_TRUE(Doc);
    EXPECT_TRUE(Doc->bSynced);
    EXPECT_EQ(Doc->Origin, Source::YtmTimed);
    EXPECT_EQ(Doc->Attribution, "Source: Example Lyrics Co");
    ASSERT_EQ(Doc->Lines.size(), 11u) << "the leading \xE2\x99\xAA cue is an instrumental marker, not a line";
    EXPECT_EQ(Doc->Lines[0].Text, "Synthetic line 1");
    EXPECT_EQ(Doc->Lines[0].StartMs, 17'943);
    EXPECT_EQ(Doc->Lines[0].EndMs, 21'923);
    EXPECT_EQ(Doc->Lines.back().EndMs, 55'023) << "the last cue's end is kept";
    const Cursor Intro = Locate(*Doc, 9'000);
    EXPECT_TRUE(Intro.bInGap) << "18 s instrumental intro";
}

TEST(YtmTimedLyrics, LinesWithoutAnyCueRangeAreAnUntimedAnswer) {
    // Shape seen live 2026-11-26: timedLyricsData with lyricLine only.
    Result<nlohmann::json> Response = ParseJson(
        R"({"contents":{"elementRenderer":{"newElement":{"type":{"componentType":{"model":{"timedLyricsModel":{"lyricsData":{"timedLyricsData":[{"lyricLine":"Line one"},{"lyricLine":"Line two"}]}}}}}}}}})");
    ASSERT_TRUE(Response);
    EXPECT_FALSE(ParseYtmTimedLyrics(*Response, 214'000).has_value());
}

TEST(YtmTimedLyrics, OtherShapesAndHostileCuesAreHandled) {
    EXPECT_FALSE(ParseYtmTimedLyrics(nlohmann::json::object(), 0));
    EXPECT_FALSE(ParseYtmTimedLyrics(nlohmann::json::parse(R"({"contents":{"sectionListRenderer":{}}})"), 0)) << "plain-lyrics shape";
    const auto Cues = nlohmann::json::parse(R"({"contents":{"elementRenderer":{"newElement":{"type":{"componentType":{"model":{"timedLyricsModel":{"lyricsData":{
        "sourceMessage": 5,
        "timedLyricsData":[
          {"lyricLine":"ok","cueRange":{"startTimeMilliseconds":"1000","endTimeMilliseconds":"2000"}},
          {"lyricLine":"huge","cueRange":{"startTimeMilliseconds":"99999999999999999999"}},
          {"lyricLine":"neg","cueRange":{"startTimeMilliseconds":"-5"}},
          {"lyricLine":7,"cueRange":{"startTimeMilliseconds":"3000"}},
          {"lyricLine":"num","cueRange":{"startTimeMilliseconds":4000,"endTimeMilliseconds":"x"}},
          {"cueRange":"nope"},
          "garbage"
        ]}}}}}}}}})");
    const std::optional<Document> Doc = ParseYtmTimedLyrics(Cues, 10'000);
    ASSERT_TRUE(Doc);
    ASSERT_EQ(Doc->Lines.size(), 2u);
    EXPECT_EQ(Doc->Lines[0].Text, "ok");
    EXPECT_EQ(Doc->Lines[0].EndMs, 2'000);
    EXPECT_EQ(Doc->Lines[1].StartMs, 4'000);
    EXPECT_TRUE(Doc->Attribution.empty());
}

TEST(YtmTimedProvider, NeedsAValidBrowseIdAndScoresTop) {
    int Calls = 0;
    YtmTimedProvider Provider([&](const std::string& Id, std::int64_t, const std::stop_token&) -> Result<std::optional<Document>> {
        ++Calls;
        EXPECT_EQ(Id, "MPLYt_example1");
        return ParseLrc("[00:01.00]x\n", 0);
    });
    TrackQuery Query = ExampleQuery();
    Result<std::optional<ProviderAnswer>> Answer = Provider.Fetch(Query, {});
    ASSERT_TRUE(Answer && *Answer);
    EXPECT_EQ((*Answer)->Confidence, Confidence::YtmTimed);
    EXPECT_EQ((*Answer)->Doc.VideoId, "abcdefghijk");
    Query.LyricsBrowseId = "MPLYt/../../etc";
    EXPECT_FALSE(*Provider.Fetch(Query, {}));
    Query.LyricsBrowseId.clear();
    EXPECT_FALSE(*Provider.Fetch(Query, {}));
    EXPECT_EQ(Calls, 1);
}

// --- YTM plain (8.1.3) ---

TEST(YtmPlainProvider, WrapsPlainLyricsAsAnUnsyncedDocument) {
    const Document Doc = FromPlainLyrics(Pages::PlainLyrics{.Text = "One\nTwo\n\nThree", .Source = "Source: LyricFind"});
    EXPECT_FALSE(Doc.bSynced);
    EXPECT_EQ(Doc.Origin, Source::YtmPlain);
    EXPECT_EQ(Doc.Attribution, "Source: LyricFind");
    ASSERT_EQ(Doc.Lines.size(), 3u);
    EXPECT_EQ(Doc.Lines[2].Verse, 1);

    YtmPlainProvider Provider([](const std::string&, const std::stop_token&) -> Result<std::optional<Pages::PlainLyrics>> {
        return Pages::PlainLyrics{.Text = "Hello", .Source = "Source: X"};
    });
    Result<std::optional<ProviderAnswer>> Answer = Provider.Fetch(ExampleQuery(), {});
    ASSERT_TRUE(Answer && *Answer);
    EXPECT_EQ((*Answer)->Confidence, Confidence::YtmPlain);
    EXPECT_EQ((*Answer)->Doc.VideoId, "abcdefghijk");
}

// --- LRCLIB (8.1.2) ---

TEST(LrclibProvider, UrlsArePinnedAndEncoded) {
    TrackQuery Query = ExampleQuery();
    Query.Title = "A&B / C?=#";
    Query.Artist = "Bj\xC3\xB6rk";
    Query.DurationMs = 213'560;
    EXPECT_EQ(LrclibProvider::BuildGetUrl(Query),
              "https://lrclib.net/api/get?track_name=A%26B%20%2F%20C%3F%3D%23&artist_name=Bj%C3%B6rk&album_name=Example%20Album&duration=214");
    EXPECT_EQ(LrclibProvider::BuildSearchUrl(Query), "https://lrclib.net/api/search?track_name=A%26B%20%2F%20C%3F%3D%23&artist_name=Bj%C3%B6rk");
    Query.Title = std::string(5'000, 'a');
    EXPECT_LT(LrclibProvider::BuildSearchUrl(Query).size(), 700u) << "parameters are capped";
}

TEST(LrclibProvider, NormalisesTitlesForMatching) {
    EXPECT_EQ(LrclibProvider::NormaliseForMatch("Song (feat. Someone) [Remastered 2009]"), "song");
    EXPECT_EQ(LrclibProvider::NormaliseForMatch("  Don't   Stop-Me!  "), "don t stop me");
    EXPECT_EQ(LrclibProvider::NormaliseForMatch("((("), "");
}

TEST(LrclibProvider, GetHitIsSyncedAndExact) {
    FakeLrclib Fake;
    Fake.GetBody = ReadFixture("lrclib_get.json");
    LrclibProvider Provider(Fake.Fn());
    Result<std::optional<ProviderAnswer>> Answer = Provider.Fetch(ExampleQuery(), {});
    ASSERT_TRUE(Answer && *Answer);
    const ProviderAnswer& A = **Answer;
    EXPECT_EQ(A.Confidence, Confidence::LrclibExactSynced);
    EXPECT_EQ(A.Doc.Origin, Source::Lrclib);
    EXPECT_EQ(A.Doc.Attribution, "LRCLIB");
    ASSERT_EQ(A.Doc.Lines.size(), 3u);
    EXPECT_EQ(A.Doc.Lines[1].EndMs, 27'040) << "the empty stamp ends the line";
    EXPECT_EQ(A.Doc.Lines[2].Verse, 1);
    ASSERT_EQ(Fake.Requests.size(), 1u);
    const HttpRequest& R = Fake.Requests[0];
    EXPECT_TRUE(R.Url.starts_with("https://lrclib.net/api/get?"));
    EXPECT_FALSE(R.bFollowRedirects);
    EXPECT_EQ(R.MaxResponseBytes, LrclibProvider::MaxGetBytes);
    EXPECT_TRUE(R.Headers.at("User-Agent").starts_with("Unrecorded/"));
    EXPECT_FALSE(R.Headers.contains("Cookie"));
}

TEST(LrclibProvider, GetMissFallsBackToSearchAndPicksTheRightCandidate) {
    FakeLrclib Fake;
    Fake.GetStatus = 404;
    Fake.SearchBody = ReadFixture("lrclib_search.json");
    LrclibProvider Provider(Fake.Fn());
    Result<std::optional<ProviderAnswer>> Answer = Provider.Fetch(ExampleQuery(), {});
    ASSERT_TRUE(Answer && *Answer);
    EXPECT_EQ((*Answer)->Doc.Lines[0].Text, "Right synced");
    EXPECT_EQ((*Answer)->Confidence, Confidence::LrclibSearchSynced);
    ASSERT_EQ(Fake.Requests.size(), 2u);
    EXPECT_TRUE(Fake.Requests[1].Url.starts_with("https://lrclib.net/api/search?"));
}

TEST(LrclibProvider, SearchRejectsWrongSongsArtistsAndDurations) {
    TrackQuery Query = ExampleQuery();
    Query.DurationMs = 100'000; // nothing in the fixture is within 2 s
    EXPECT_FALSE(LrclibProvider::ParseSearchResponse(ReadFixture("lrclib_search.json"), Query));
    Query = ExampleQuery();
    Query.Artist = "Nobody";
    EXPECT_FALSE(LrclibProvider::ParseSearchResponse(ReadFixture("lrclib_search.json"), Query));
}

TEST(LrclibProvider, UnknownDurationSkipsGetAndScoresLower) {
    FakeLrclib Fake;
    Fake.SearchBody = ReadFixture("lrclib_search.json");
    LrclibProvider Provider(Fake.Fn());
    TrackQuery Query = ExampleQuery();
    Query.DurationMs = 0;
    Result<std::optional<ProviderAnswer>> Answer = Provider.Fetch(Query, {});
    ASSERT_TRUE(Answer && *Answer);
    EXPECT_LT((*Answer)->Confidence, Confidence::LrclibSearchSynced);
    ASSERT_EQ(Fake.Requests.size(), 1u);
    EXPECT_TRUE(Fake.Requests[0].Url.find("/api/search?") != std::string::npos);
}

TEST(LrclibProvider, DisabledSendsNothing) {
    FakeLrclib Fake;
    LrclibProvider Provider(Fake.Fn(), false);
    Result<std::optional<ProviderAnswer>> Answer = Provider.Fetch(ExampleQuery(), {});
    ASSERT_TRUE(Answer);
    EXPECT_FALSE(*Answer);
    EXPECT_TRUE(Fake.Requests.empty());
    Provider.SetEnabled(true);
    (void)Provider.Fetch(ExampleQuery(), {});
    EXPECT_FALSE(Fake.Requests.empty());
}

TEST(LrclibProvider, ServerErrorsAndRedirectsAreErrorsNotMisses) {
    FakeLrclib Fake;
    Fake.GetStatus = 302;
    LrclibProvider Provider(Fake.Fn());
    Result<std::optional<ProviderAnswer>> Answer = Provider.Fetch(ExampleQuery(), {});
    ASSERT_FALSE(Answer);
    EXPECT_EQ(Answer.error().HttpStatus, 302);
    Fake.GetStatus = 404;
    Fake.SearchStatus = 503;
    EXPECT_FALSE(Provider.Fetch(ExampleQuery(), {}));
}

// Hits lrclib.net (public, no account): two requests at most. Run deliberately (win-debug-live).
TEST(LrclibProvider, LIVE_FindsAWellKnownSong) {
    HttpClient Http{DefaultUserAgent};
    LrclibProvider Provider([&](const HttpRequest& R, const std::stop_token& T) { return Http.Send(R, T); });
    const TrackQuery Query{.VideoId = "dQw4w9WgXcQ", .Title = "Never Gonna Give You Up", .Artist = "Rick Astley", .Album = "Whenever You Need Somebody",
                           .DurationMs = 214'000};
    Result<std::optional<ProviderAnswer>> Answer = Provider.Fetch(Query, {});
    ASSERT_TRUE(Answer) << Answer.error().ToString();
    ASSERT_TRUE(*Answer);
    EXPECT_TRUE((*Answer)->Doc.bSynced);
    EXPECT_GE((*Answer)->Confidence, Confidence::AcceptAtOnce);
    EXPECT_GT((*Answer)->Doc.Lines.size(), 20u);
}

TEST(LrclibProvider, HostileBodiesNeverThrow) {
    const TrackQuery Query = ExampleQuery();
    for (const char* Body : {"", "null", "[]", "{}", "[1,2,3]", "{\"syncedLyrics\":5,\"plainLyrics\":[]}", "{\"duration\":1e308,\"syncedLyrics\":\"[00:01.00]x\"}",
                             "{\"duration\":-1,\"syncedLyrics\":\"[00:01.00]x\"}", "{\"instrumental\":true,\"syncedLyrics\":\"[00:01.00]x\"}", "[{\"trackName\":null}]",
                             "{\"a\":[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]]]]]]]]]]]]]]]}", "not json at all"}) {
        EXPECT_NO_THROW({
            (void)LrclibProvider::ParseGetResponse(Body, Query);
            (void)LrclibProvider::ParseSearchResponse(Body, Query);
        }) << Body;
    }
    EXPECT_FALSE(LrclibProvider::ParseGetResponse("{\"instrumental\":true,\"syncedLyrics\":\"[00:01.00]x\"}", Query)) << "instrumental means no lyrics";
    EXPECT_TRUE(LrclibProvider::ParseGetResponse("{\"duration\":-1,\"syncedLyrics\":\"[00:01.00]x\"}", Query)) << "a bad duration is ignored, not trusted";
}
