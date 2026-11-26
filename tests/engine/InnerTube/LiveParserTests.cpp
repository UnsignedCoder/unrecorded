#include <gtest/gtest.h>

#include <set>
#include <string>

#include "tests/engine/InnerTube/LiveSession.h"
#include "tests/engine/InnerTube/ParserCheck.h"

using namespace unsignedhx;
using namespace unsignedhx::ParserCheck;

// 2.3 LIVE_ smoke tests: one per parser family, one or two requests each (the playlist walk
// takes four), through MusicApi so the RateLimiter applies. They check structure only
// (non-empty, well-formed ids, the metadata schema), never content, which changes daily.
// Run deliberately: ctest --preset win-debug-live -R LiveParsers

namespace {
    /** Popular public catalogue items every check can rely on. */
    constexpr const char* KnownVideo = "dQw4w9WgXcQ";
    constexpr const char* KnownAlbum = "MPREb_dcYZhAh5urI";
    constexpr const char* KnownArtist = "UCwZEU0wAwIyZb4x5G_KJp2w";
    /** A public playlist of about 4,800 tracks (100 per batch). */
    constexpr const char* LargePlaylist = "PLSI_WeoE2KL14ahuE_wAjsMIdDogHlkMP";
} // namespace

// 2.3.1
TEST(LiveParsers, LIVE_HomeAndOneContinuation) {
    YTM_OPEN_LIVE_SESSION(Live);
    LiveTest::RequestBudget Budget(Live->Client, 2);
    const auto Home = Live->Api.GetShelfPage(Pages::BrowseIds::Home);
    ASSERT_TRUE(Home) << Home.error().ToString();
    ASSERT_FALSE(Home->Shelves.empty());
    ExpectWellFormed(AllCards(*Home));
    ExpectWellFormed(AllTracks(*Home));
    ASSERT_FALSE(Home->ContinuationToken.empty());
    const auto More = Live->Api.GetContinuation(Home->ContinuationToken);
    ASSERT_TRUE(More) << More.error().ToString();
    EXPECT_FALSE(More->Shelves.empty());
    ExpectWellFormed(AllCards(*More));
}

// 2.3.2
TEST(LiveParsers, LIVE_ExploreNewReleasesChartsAndMoods) {
    YTM_OPEN_LIVE_SESSION(Live);
    LiveTest::RequestBudget Budget(Live->Client, 3);
    const auto Releases = Live->Api.GetShelfPage(Pages::BrowseIds::NewReleases);
    ASSERT_TRUE(Releases) << Releases.error().ToString();
    EXPECT_FALSE(AllCards(*Releases).empty());
    ExpectWellFormed(AllCards(*Releases));

    const auto Charts = Live->Api.GetShelfPage(Pages::BrowseIds::Charts);
    ASSERT_TRUE(Charts) << Charts.error().ToString();
    EXPECT_FALSE(Charts->Shelves.empty());
    EXPECT_FALSE(Charts->Countries.empty()) << "country picker";
    for (const auto& [Name, Code] : Charts->Countries) {
        EXPECT_EQ(Code.size(), 2u) << Name;
    }
    ExpectWellFormed(AllCards(*Charts));

    const auto Moods = Live->Api.GetShelfPage(Pages::BrowseIds::MoodsAndGenres);
    ASSERT_TRUE(Moods) << Moods.error().ToString();
    const std::vector<Card> MoodCards = AllCards(*Moods);
    ASSERT_FALSE(MoodCards.empty());
    for (const Card& C : MoodCards) {
        EXPECT_EQ(C.Kind, ItemKind::Mood) << C.Title;
        EXPECT_FALSE(C.BrowseParams.empty()) << C.Title;
    }
}

// 2.3.3: the account's own library. Any tab may legitimately be empty, so only the shape is checked.
TEST(LiveParsers, LIVE_LibraryTabs) {
    YTM_OPEN_LIVE_SESSION(Live);
    LiveTest::RequestBudget Budget(Live->Client, 5);
    for (const char* Id : {Pages::BrowseIds::LibraryPlaylists, Pages::BrowseIds::LibrarySongs, Pages::BrowseIds::LibraryAlbums,
                           Pages::BrowseIds::LibraryArtists, Pages::BrowseIds::LibrarySubscriptions}) {
        const auto Page = Live->Api.GetShelfPage(Id);
        ASSERT_TRUE(Page) << Id << ": " << Page.error().ToString();
        std::vector<Card> Cards = AllCards(*Page);
        // The playlists grid opens with the "New playlist" tile, which has nothing to browse.
        std::erase_if(Cards, [](const Card& C) { return C.BrowseId.empty() && C.VideoId.empty() && C.PlaylistId.empty(); });
        ExpectWellFormed(Cards);
        ExpectWellFormed(AllTracks(*Page));
    }
}

// 2.3.4
TEST(LiveParsers, LIVE_LikedSongsFirstPage) {
    YTM_OPEN_LIVE_SESSION(Live);
    LiveTest::RequestBudget Budget(Live->Client, 1);
    const auto Liked = Live->Api.GetPlaylistFirstPage("LM");
    ASSERT_TRUE(Liked) << Liked.error().ToString();
    EXPECT_EQ(Liked->Id, "LM");
    EXPECT_FALSE(Liked->Title.empty());
    ExpectWellFormed(Liked->Tracks);
    for (const Track& T : Liked->Tracks) {
        EXPECT_EQ(T.Like, LikeStatus::Like) << T.VideoId;
    }
}

// 2.3.5
TEST(LiveParsers, LIVE_HistoryRowsHaveRemoveTokens) {
    YTM_OPEN_LIVE_SESSION(Live);
    LiveTest::RequestBudget Budget(Live->Client, 1);
    const auto History = Live->Api.GetShelfPage(Pages::BrowseIds::History);
    ASSERT_TRUE(History) << History.error().ToString();
    const std::vector<Track> Rows = AllTracks(*History);
    ExpectWellFormed(Rows);
    for (const Track& T : Rows) {
        EXPECT_FALSE(T.FeedbackHistoryRemoveToken.empty()) << T.VideoId;
    }
}

// 2.3.6: the continuation loop over a large public playlist, capped at three continuation
// batches here. The full walk (thousands of tracks) is what CollectionStore and LibrarySync do.
TEST(LiveParsers, LIVE_LargePlaylistFollowsThreeContinuations) {
    YTM_OPEN_LIVE_SESSION(Live);
    LiveTest::RequestBudget Budget(Live->Client, 4);
    auto First = Live->Api.GetPlaylistFirstPage(LargePlaylist);
    ASSERT_TRUE(First) << First.error().ToString();
    EXPECT_EQ(First->Id, LargePlaylist);
    EXPECT_GT(First->TrackCount, 4000);
    EXPECT_FALSE(First->bOwned);
    ASSERT_FALSE(First->Tracks.empty());
    ExpectWellFormed(First->Tracks);

    std::set<std::string> SeenTokens;
    std::size_t Total = First->Tracks.size();
    std::string Token = First->ContinuationToken;
    for (int Batch = 0; Batch < 3; ++Batch) {
        ASSERT_FALSE(Token.empty()) << "batch " << Batch;
        ASSERT_TRUE(SeenTokens.insert(Token).second) << "a token repeated: the loop would never end";
        const auto More = Live->Api.GetPlaylistContinuation(Token);
        ASSERT_TRUE(More) << More.error().ToString();
        ASSERT_FALSE(More->Tracks.empty()) << "batch " << Batch;
        ExpectWellFormed(More->Tracks);
        Total += More->Tracks.size();
        Token = More->ContinuationToken;
    }
    EXPECT_GE(Total, 300u) << "four batches of about 100";
    EXPECT_FALSE(Token.empty()) << "a 4,800-track playlist has more after 400";
}

// 2.3.7
TEST(LiveParsers, LIVE_Album) {
    YTM_OPEN_LIVE_SESSION(Live);
    LiveTest::RequestBudget Budget(Live->Client, 1);
    const auto A = Live->Api.GetAlbum(KnownAlbum);
    ASSERT_TRUE(A) << A.error().ToString();
    EXPECT_FALSE(A->Title.empty());
    EXPECT_TRUE(A->AudioPlaylistId.starts_with("OLAK5uy_")) << A->AudioPlaylistId;
    EXPECT_EQ(A->Year.size(), 4u);
    ASSERT_FALSE(A->Artists.empty());
    EXPECT_TRUE(IsBrowseId(A->Artists[0].Id, {"UC"}));
    ASSERT_FALSE(A->Tracks.empty());
    EXPECT_EQ(static_cast<int>(A->Tracks.size()), A->TrackCount);
    ExpectWellFormed(A->Tracks);
}

// 2.3.8
TEST(LiveParsers, LIVE_Artist) {
    YTM_OPEN_LIVE_SESSION(Live);
    LiveTest::RequestBudget Budget(Live->Client, 1);
    const auto A = Live->Api.GetArtist(KnownArtist);
    ASSERT_TRUE(A) << A.error().ToString();
    EXPECT_FALSE(A->Name.empty());
    EXPECT_TRUE(IsBrowseId(A->ChannelId, {"UC"}));
    ASSERT_GE(A->Shelves.size(), 3u) << "top songs, albums, singles, videos, similar";
    bool bAnyTracks = false;
    for (const Shelf& S : A->Shelves) {
        bAnyTracks = bAnyTracks || !S.Tracks.empty();
        ExpectWellFormed(S.Tracks);
        ExpectWellFormed(S.Cards);
    }
    EXPECT_TRUE(bAnyTracks) << "top songs";
}

// 2.3.9: unfiltered search, the same query filtered by the Songs chip YTM returned, and suggestions.
TEST(LiveParsers, LIVE_SearchFilterAndSuggestions) {
    YTM_OPEN_LIVE_SESSION(Live);
    LiveTest::RequestBudget Budget(Live->Client, 3);
    const auto All = Live->Api.Search("rick astley");
    ASSERT_TRUE(All) << All.error().ToString();
    EXPECT_FALSE(All->Page.Shelves.empty());
    ExpectWellFormed(AllTracks(All->Page));
    ExpectWellFormed(AllCards(All->Page));
    std::string SongsParams;
    for (const auto& [Label, Params] : All->Page.Chips) {
        if (Label == "Songs") {
            SongsParams = Params;
        }
    }
    ASSERT_FALSE(SongsParams.empty()) << "the Songs chip";
    const auto Songs = Live->Api.Search("rick astley", SongsParams);
    ASSERT_TRUE(Songs) << Songs.error().ToString();
    ASSERT_FALSE(Songs->Page.Shelves.empty());
    EXPECT_FALSE(Songs->Page.Shelves[0].Tracks.empty());
    ExpectWellFormed(AllTracks(Songs->Page));

    const auto Suggestions = Live->Api.GetSearchSuggestions("rick ast");
    ASSERT_TRUE(Suggestions) << Suggestions.error().ToString();
    EXPECT_FALSE(Suggestions->empty());
}

// 2.3.10 and 2.3.11: `next` gives the lyrics browse id, which the lyrics browse then opens.
TEST(LiveParsers, LIVE_WatchNextThenLyrics) {
    YTM_OPEN_LIVE_SESSION(Live);
    LiveTest::RequestBudget Budget(Live->Client, 2);
    const auto W = Live->Api.GetWatchNext(KnownVideo);
    ASSERT_TRUE(W) << W.error().ToString();
    ASSERT_FALSE(W->Queue.empty());
    EXPECT_EQ(W->Queue[0].VideoId, KnownVideo);
    ExpectWellFormed(W->Queue);
    EXPECT_TRUE(W->CurrentLike.has_value()) << "the player overlay's rating";
    EXPECT_TRUE(IsBrowseId(W->RelatedBrowseId, {"MPTRt"}));
    ASSERT_TRUE(IsBrowseId(W->LyricsBrowseId, {"MPLYt"})) << W->LyricsBrowseId;
    const auto Lyrics = Live->Api.GetLyrics(W->LyricsBrowseId);
    ASSERT_TRUE(Lyrics) << Lyrics.error().ToString();
    ASSERT_TRUE(Lyrics->has_value());
    EXPECT_GT((*Lyrics)->Text.size(), 100u); // never printed: lyrics are copyrighted text
    EXPECT_FALSE((*Lyrics)->Source.empty());
}

// 2.3.12
TEST(LiveParsers, LIVE_GetQueue) {
    YTM_OPEN_LIVE_SESSION(Live);
    LiveTest::RequestBudget Budget(Live->Client, 1);
    const auto Q = Live->Api.GetQueueTracks({KnownVideo, "lYBUbBu4W08"});
    ASSERT_TRUE(Q) << Q.error().ToString();
    ASSERT_EQ(Q->size(), 2u);
    EXPECT_EQ((*Q)[0].VideoId, KnownVideo);
    ExpectWellFormed(*Q);
}
