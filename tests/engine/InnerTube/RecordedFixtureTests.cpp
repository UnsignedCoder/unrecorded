#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>

#include <nlohmann/json.hpp>

#include "engine/Public/InnerTube/ContextBootstrap.h"
#include "engine/Public/InnerTube/InnerTubeClient.h"
#include "engine/Public/InnerTube/MusicApi.h"
#include "engine/Public/InnerTube/Parsers/Pages.h"
#include "engine/Public/Net/HttpClient.h"
#include "tests/engine/InnerTube/ParserCheck.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;
using namespace unsignedhx::ParserCheck;
using nlohmann::json;

// 2.3.1 to 2.3.12: real WEB_REMIX responses recorded signed in on 2026-11-26 with
// `ytm-cli record`, scrubbed with `ytm-cli scrub`, then shrunk (at most 6 rows per list,
// tracking blobs dropped, account-bound tokens replaced by "..._SYNTHETIC_n" stand-ins,
// library playlist titles renamed, lyric text replaced by synthetic lines). See docs/TESTING.md.

namespace {
    json Recorded(const char* Name) {
        std::ifstream File(std::string(YTM_TEST_FIXTURES_DIR) + "/recorded/" + Name, std::ios::binary);
        EXPECT_TRUE(File.good()) << Name;
        return json::parse(File, nullptr, false);
    }
} // namespace

// 2.3.1
TEST(RecordedFixtures, HomeAndItsContinuation) {
    const auto Home = Pages::ParseShelfPage(Recorded("home.json"));
    ASSERT_TRUE(Home) << Home.error().ToString();
    ASSERT_EQ(Home->Shelves.size(), 3u);
    EXPECT_EQ(Home->Shelves[0].Title, "Listen again");
    EXPECT_FALSE(Home->Chips.empty()) << "mood chips";
    EXPECT_FALSE(Home->ContinuationToken.empty());
    ExpectWellFormed(AllCards(*Home));
    ExpectWellFormed(AllTracks(*Home));

    const auto More = Pages::ParseContinuation(Recorded("home_continuation.json"));
    ASSERT_TRUE(More) << More.error().ToString();
    ASSERT_EQ(More->Shelves.size(), 3u);
    EXPECT_EQ(More->Shelves[0].Title, "Mixed for you");
    EXPECT_FALSE(More->ContinuationToken.empty()) << "home keeps paging";
    ExpectWellFormed(AllCards(*More));
}

// 2.3.2
TEST(RecordedFixtures, ExploreNewReleasesChartsAndMoods) {
    const auto Releases = Pages::ParseShelfPage(Recorded("new_releases.json"));
    ASSERT_TRUE(Releases) << Releases.error().ToString();
    ASSERT_GE(Releases->Shelves.size(), 2u);
    const std::vector<Card> ReleaseCards = AllCards(*Releases);
    EXPECT_GE(ReleaseCards.size(), 6u);
    ExpectWellFormed(ReleaseCards);

    const auto Charts = Pages::ParseShelfPage(Recorded("charts.json"));
    ASSERT_TRUE(Charts) << Charts.error().ToString();
    EXPECT_GE(Charts->Shelves.size(), 3u);
    EXPECT_FALSE(Charts->Countries.empty()) << "country picker";
    EXPECT_FALSE(Charts->Country.empty());
    ExpectWellFormed(AllCards(*Charts));

    const auto Moods = Pages::ParseShelfPage(Recorded("moods_and_genres.json"));
    ASSERT_TRUE(Moods) << Moods.error().ToString();
    const std::vector<Card> MoodCards = AllCards(*Moods);
    ASSERT_EQ(MoodCards.size(), 18u);
    for (const Card& C : MoodCards) {
        EXPECT_EQ(C.Kind, ItemKind::Mood) << C.Title;
        EXPECT_FALSE(C.BrowseParams.empty()) << C.Title;
        EXPECT_TRUE(C.Subtitle.empty()) << "params never leak into display text";
    }
}

// 2.3.3
TEST(RecordedFixtures, LibraryTabs) {
    const auto Playlists = Pages::ParseShelfPage(Recorded("library_playlists.json"));
    ASSERT_TRUE(Playlists) << Playlists.error().ToString();
    std::vector<Card> Lists = AllCards(*Playlists);
    ASSERT_GE(Lists.size(), 2u);
    // The grid opens with the "New playlist" tile (a createPlaylistEndpoint, nothing to browse).
    EXPECT_TRUE(Lists.front().BrowseId.empty());
    Lists.erase(Lists.begin());
    ExpectWellFormed(Lists);

    const auto Songs = Pages::ParseShelfPage(Recorded("library_songs.json"));
    ASSERT_TRUE(Songs) << Songs.error().ToString();
    const std::vector<Track> SongTracks = AllTracks(*Songs);
    ASSERT_EQ(SongTracks.size(), 5u) << "six rows, the first is \"Shuffle all\" (no video)";
    ExpectWellFormed(SongTracks);
    // Library rows carry the add/remove toggle (one recorded row, an upload-like entry, has none).
    const auto WithToken = std::count_if(SongTracks.begin(), SongTracks.end(), [](const Track& T) { return !T.FeedbackRemoveToken.empty(); });
    EXPECT_GE(WithToken, 4);
    EXPECT_FALSE(Songs->Shelves.at(0).ContinuationToken.empty() && Songs->ContinuationToken.empty()) << "more songs to page";

    for (const char* Name : {"library_albums.json", "library_artists.json", "library_subscriptions.json"}) {
        const auto Page = Pages::ParseShelfPage(Recorded(Name));
        ASSERT_TRUE(Page) << Name << ": " << Page.error().ToString();
        const std::vector<Card> Cards = AllCards(*Page);
        EXPECT_FALSE(Cards.empty()) << Name;
        ExpectWellFormed(Cards);
    }
}

// 2.3.4
TEST(RecordedFixtures, LikedSongs) {
    const auto Liked = Pages::ParsePlaylist(Recorded("liked_songs.json"), "VLLM");
    ASSERT_TRUE(Liked) << Liked.error().ToString();
    EXPECT_EQ(Liked->Id, "LM");
    EXPECT_EQ(Liked->Title, "Liked music");
    ASSERT_EQ(Liked->Tracks.size(), 6u);
    ExpectWellFormed(Liked->Tracks);
    for (const Track& T : Liked->Tracks) {
        EXPECT_EQ(T.Like, LikeStatus::Like) << T.VideoId;
    }
}

// 2.3.5
TEST(RecordedFixtures, HistoryRowsCarryTheirRemoveToken) {
    const auto History = Pages::ParseShelfPage(Recorded("history.json"));
    ASSERT_TRUE(History) << History.error().ToString();
    ASSERT_EQ(History->Shelves.size(), 4u);
    EXPECT_EQ(History->Shelves[0].Title, "Today");
    const std::vector<Track> Rows = AllTracks(*History);
    ASSERT_EQ(Rows.size(), 24u);
    ExpectWellFormed(Rows);
    for (const Track& T : Rows) {
        EXPECT_TRUE(T.FeedbackHistoryRemoveToken.starts_with("FEEDBACKTOKEN_SYNTHETIC_")) << T.VideoId;
    }
}

// 2.3.6
TEST(RecordedFixtures, LargePublicPlaylistAndContinuation) {
    const auto P = Pages::ParsePlaylist(Recorded("playlist_public.json"), "VLPLSI_WeoE2KL14ahuE_wAjsMIdDogHlkMP");
    ASSERT_TRUE(P) << P.error().ToString();
    EXPECT_EQ(P->Id, "PLSI_WeoE2KL14ahuE_wAjsMIdDogHlkMP");
    EXPECT_EQ(P->TrackCount, 4805) << "\"6.3k views • 4,805 tracks • 14 days\": the views are skipped";
    EXPECT_EQ(P->DurationLabel, "14 days");
    EXPECT_FALSE(P->bOwned);
    EXPECT_EQ(P->Tracks.size(), 6u);
    ExpectWellFormed(P->Tracks);
    EXPECT_FALSE(P->ContinuationToken.empty());

    const auto Batch = Pages::ParseContinuation(Recorded("playlist_continuation.json"));
    ASSERT_TRUE(Batch) << Batch.error().ToString();
    ASSERT_EQ(Batch->Shelves.size(), 1u);
    EXPECT_EQ(Batch->Shelves[0].Tracks.size(), 6u);
    ExpectWellFormed(Batch->Shelves[0].Tracks);
    EXPECT_FALSE(Batch->ContinuationToken.empty()) << "the next batch chains on";
}

// 2.3.7
TEST(RecordedFixtures, AlbumHeaderTracksAndLibraryToggle) {
    const auto A = Pages::ParseAlbum(Recorded("album.json"), "MPREb_dcYZhAh5urI");
    ASSERT_TRUE(A) << A.error().ToString();
    EXPECT_EQ(A->Title, "Whenever You Need Somebody");
    EXPECT_EQ(A->AudioPlaylistId, "OLAK5uy_nmDUsWOMoEcz0SsVqUwir0oxu-k1oUyXE");
    EXPECT_EQ(A->Year, "1987");
    EXPECT_EQ(A->TrackCount, 10);
    EXPECT_FALSE(A->bInLibrary) << "the header's Save to library toggle was off";
    ASSERT_FALSE(A->Artists.empty());
    EXPECT_TRUE(IsBrowseId(A->Artists[0].Id, {"UC"}));
    ASSERT_EQ(A->Tracks.size(), 6u);
    ExpectWellFormed(A->Tracks);
    EXPECT_EQ(A->Tracks[0].VideoId, "lYBUbBu4W08");
    EXPECT_EQ(A->Tracks[0].Album.Name, A->Title);
    EXPECT_FALSE(A->MoreShelves.empty());
}

// 2.3.8
TEST(RecordedFixtures, ArtistShelves) {
    const auto A = Pages::ParseArtist(Recorded("artist.json"), "UCwZEU0wAwIyZb4x5G_KJp2w");
    ASSERT_TRUE(A) << A.error().ToString();
    EXPECT_EQ(A->Name, "Rick Astley");
    EXPECT_FALSE(A->bSubscribed);
    EXPECT_EQ(A->ChannelId, "UCuAXFkgsw1L7xaCfnd5JJOw") << "the subscribe button's channel, not the page id";
    EXPECT_FALSE(A->SubscribeParams.empty());
    EXPECT_FALSE(A->SubscriberCountText.empty());
    EXPECT_FALSE(A->ShuffleId.empty() && A->RadioId.empty());
    ASSERT_GE(A->Shelves.size(), 7u);
    EXPECT_EQ(A->Shelves[0].Title, "Top songs");
    EXPECT_EQ(A->Shelves[0].Tracks.size(), 5u);
    ExpectWellFormed(A->Shelves[0].Tracks);
    bool bAlbums = false;
    bool bSimilar = false;
    for (const Shelf& S : A->Shelves) {
        bAlbums = bAlbums || S.Title == "Albums";
        bSimilar = bSimilar || S.Title == "Fans might also like";
        ExpectWellFormed(S.Cards);
    }
    EXPECT_TRUE(bAlbums);
    EXPECT_TRUE(bSimilar);
}

// 2.3.9
TEST(RecordedFixtures, SearchFilteredSearchAndSuggestions) {
    const auto All = Pages::ParseSearch(Recorded("search.json"));
    ASSERT_TRUE(All) << All.error().ToString();
    ASSERT_TRUE(All->TopResult.has_value());
    EXPECT_EQ(All->TopResult->Title, "Rick Astley");
    EXPECT_GE(All->Page.Chips.size(), 5u);
    EXPECT_FALSE(All->Page.Shelves.empty());
    ExpectWellFormed(AllTracks(All->Page));
    ExpectWellFormed(AllCards(All->Page));

    const auto Songs = Pages::ParseSearch(Recorded("search_songs.json"));
    ASSERT_TRUE(Songs) << Songs.error().ToString();
    ASSERT_EQ(Songs->Page.Shelves.size(), 1u);
    EXPECT_EQ(Songs->Page.Shelves[0].Title, "Songs");
    EXPECT_EQ(Songs->Page.Shelves[0].Tracks.size(), 6u);
    ExpectWellFormed(Songs->Page.Shelves[0].Tracks);

    const std::vector<std::string> Suggestions = Pages::ParseSearchSuggestions(Recorded("search_suggestions.json"));
    ASSERT_FALSE(Suggestions.empty());
    for (const std::string& S : Suggestions) {
        EXPECT_FALSE(S.empty());
    }
}

// 2.3.10
TEST(RecordedFixtures, WatchNextQueueTabsAndRating) {
    const auto W = Pages::ParseWatchNext(Recorded("next.json"));
    ASSERT_TRUE(W) << W.error().ToString();
    EXPECT_EQ(W->LyricsBrowseId, "MPLYt_6AEOVn4k62q");
    EXPECT_EQ(W->RelatedBrowseId, "MPTRt_6AEOVn4k62q");
    // A bare videoId (no playlist or radio context) answers with just the track itself.
    ASSERT_EQ(W->Queue.size(), 1u);
    EXPECT_EQ(W->Queue[0].VideoId, "dQw4w9WgXcQ");
    ExpectWellFormed(W->Queue);
    EXPECT_FALSE(W->Counterparts.empty());
    ASSERT_TRUE(W->CurrentLike.has_value()) << "player overlay rating";
    EXPECT_EQ(*W->CurrentLike, LikeStatus::Like);
}

// 2.3.11
TEST(RecordedFixtures, PlainLyricsWithSyntheticText) {
    const auto L = Pages::ParseLyrics(Recorded("lyrics.json"));
    ASSERT_TRUE(L.has_value());
    EXPECT_TRUE(L->Text.starts_with("Synthetic lyric line 1"));
    EXPECT_FALSE(L->Source.empty());
}

// 2.3.12
TEST(RecordedFixtures, GetQueue) {
    const std::vector<Track> Q = Pages::ParseQueue(Recorded("get_queue.json"));
    ASSERT_EQ(Q.size(), 2u);
    EXPECT_EQ(Q[0].VideoId, "dQw4w9WgXcQ");
    EXPECT_EQ(Q[1].VideoId, "lYBUbBu4W08");
    ExpectWellFormed(Q);
    EXPECT_GT(Q[1].DurationSeconds, 200);
}

// 2.4: bad ids are refused before anything reaches the network (the request counter stays 0).
TEST(MusicApiMutations, BadIdsAreRefusedWithoutARequest) {
    HttpClient Http(DefaultUserAgent);
    ContextBootstrap Bootstrap(Http, Testing::TestTempDir("ytm-mutation-offline-context.json"));
    InnerTubeClient Client(Http, Bootstrap);
    MusicApi Api(Client);
    EXPECT_EQ(Api.RateTrack("not-a-video-id", LikeStatus::Like).error().Code, ErrorCode::InvalidArgument);
    EXPECT_EQ(Api.RatePlaylist("", LikeStatus::Like).error().Code, ErrorCode::InvalidArgument);
    EXPECT_EQ(Api.RatePlaylist("VLOLAK5uy_x\"},{\"evil", LikeStatus::Indifferent).error().Code, ErrorCode::InvalidArgument);
    EXPECT_EQ(Api.CreatePlaylist("t", "d", "FRIENDS").error().Code, ErrorCode::InvalidArgument);
    EXPECT_EQ(Api.SendFeedback({}).error().Code, ErrorCode::InvalidArgument);
    EXPECT_EQ(Client.GetRequestCount(), 0u);
}
