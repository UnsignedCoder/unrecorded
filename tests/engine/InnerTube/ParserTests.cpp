#include <gtest/gtest.h>

#include <fstream>
#include <string>

#include <nlohmann/json.hpp>

#include "engine/Public/InnerTube/Parsers/Nav.h"
#include "engine/Public/InnerTube/Parsers/Pages.h"
#include "engine/Public/InnerTube/Parsers/Renderers.h"

using namespace unsignedhx;
using nlohmann::json;

// Synthetic fixtures shaped like real InnerTube responses (renderer names and paths match
// the WEB_REMIX client). Replaced or augmented by scrubbed real recordings in tests/fixtures.

namespace {
    json ArtistRun(const char* Name, const char* Id) {
        return {{"text", Name}, {"navigationEndpoint", {{"browseEndpoint", {{"browseId", Id},
            {"browseEndpointContextSupportedConfigs", {{"browseEndpointContextMusicConfig", {{"pageType", "MUSIC_PAGE_TYPE_ARTIST"}}}}}}}}}};
    }
    json AlbumRun(const char* Name, const char* Id) {
        return {{"text", Name}, {"navigationEndpoint", {{"browseEndpoint", {{"browseId", Id},
            {"browseEndpointContextSupportedConfigs", {{"browseEndpointContextMusicConfig", {{"pageType", "MUSIC_PAGE_TYPE_ALBUM"}}}}}}}}}};
    }
    json Flex(json Runs) {
        return {{"musicResponsiveListItemFlexColumnRenderer", {{"text", {{"runs", std::move(Runs)}}}}}};
    }
    json SongRow(const char* VideoId, const char* Title, bool bGrey = false) {
        json Row = {
            {"flexColumns", json::array({Flex(json::array({{{"text", Title}, {"navigationEndpoint", {{"watchEndpoint", {{"videoId", VideoId}}}}}}})),
                                         Flex(json::array({ArtistRun("Artist A", "UCaaa"), {{"text", " & "}}, ArtistRun("Artist B", "UCbbb")})),
                                         Flex(json::array({AlbumRun("The Album", "MPREb_x")}))})},
            {"fixedColumns", json::array({{{"musicResponsiveListItemFixedColumnRenderer", {{"text", {{"runs", json::array({{{"text", "3:33"}}})}}}}}}})},
            {"playlistItemData", {{"videoId", VideoId}, {"playlistSetVideoId", "SETID1"}}},
            {"thumbnail", {{"musicThumbnailRenderer", {{"thumbnail", {{"thumbnails", json::array({{{"url", "small"}, {"width", 60}}, {{"url", "big"}, {"width", 544}}})}}}}}}},
            {"badges", json::array({{{"musicInlineBadgeRenderer", {{"icon", {{"iconType", "MUSIC_EXPLICIT_BADGE"}}}}}}})},
            {"menu", {{"menuRenderer", {
                {"items", json::array({{{"toggleMenuServiceItemRenderer", {{"defaultIcon", {{"iconType", "LIBRARY_ADD"}}},
                    {"defaultServiceEndpoint", {{"feedbackEndpoint", {{"feedbackToken", "ADD_TOK"}}}}},
                    {"toggledServiceEndpoint", {{"feedbackEndpoint", {{"feedbackToken", "REMOVE_TOK"}}}}}}}}})},
                {"topLevelButtons", json::array({{{"likeButtonRenderer", {{"likeStatus", "LIKE"}}}}})}}}}}};
        if (bGrey) {
            Row["musicItemRendererDisplayPolicy"] = "MUSIC_ITEM_RENDERER_DISPLAY_POLICY_GREY_OUT";
        }
        return {{"musicResponsiveListItemRenderer", Row}};
    }
    json AlbumTile(const char* Title, const char* BrowseId, const char* Type) {
        return {{"musicTwoRowItemRenderer", {
            {"title", {{"runs", json::array({{{"text", Title}}})}}},
            {"subtitle", {{"runs", json::array({{{"text", Type}}, {{"text", " â€¢ "}}, ArtistRun("Artist A", "UCaaa"), {{"text", " â€¢ "}}, {{"text", "2024"}}})}}},
            {"navigationEndpoint", {{"browseEndpoint", {{"browseId", BrowseId},
                {"browseEndpointContextSupportedConfigs", {{"browseEndpointContextMusicConfig", {{"pageType", "MUSIC_PAGE_TYPE_ALBUM"}}}}}}}}},
            {"thumbnailRenderer", {{"musicThumbnailRenderer", {{"thumbnail", {{"thumbnails", json::array({{{"url", "tile"}, {"width", 226}}})}}}}}}}}}};
    }
} // namespace

TEST(Nav, FindTextThumbnailDuration) {
    const json Doc = {{"a", {{"b", json::array({1, 2, {{"c", "x"}}})}}}};
    EXPECT_EQ(Nav::String(Doc, {"a", "b", -1, "c"}), "x");
    EXPECT_EQ(Nav::Find(Doc, {"a", "missing"}), nullptr);
    EXPECT_EQ(Nav::Find(Doc, {"a", "b", 9}), nullptr);
    const json T = {{"runs", json::array({{{"text", "Hello "}}, {{"text", "World"}}})}};
    EXPECT_EQ(Nav::Text(&T), "Hello World");
    EXPECT_EQ(Nav::ParseDuration("3:33"), 213);
    EXPECT_EQ(Nav::ParseDuration("1:02:03"), 3723);
    EXPECT_EQ(Nav::ParseDuration("1.2M views"), 0);
}

TEST(Renderers, ListItemAsTrack) {
    const json Row = SongRow("dQw4w9WgXcQ", "My Song")["musicResponsiveListItemRenderer"];
    const auto T = Renderers::ParseListItemAsTrack(Row);
    ASSERT_TRUE(T);
    EXPECT_EQ(T->VideoId, "dQw4w9WgXcQ");
    EXPECT_EQ(T->Title, "My Song");
    ASSERT_EQ(T->Artists.size(), 2u);
    EXPECT_EQ(T->Artists[1].Id, "UCbbb");
    EXPECT_EQ(T->Album.Id, "MPREb_x");
    EXPECT_EQ(T->DurationSeconds, 213);
    EXPECT_EQ(T->SetVideoId, "SETID1");
    EXPECT_EQ(T->ThumbnailUrl, "big");
    EXPECT_TRUE(T->bExplicit);
    EXPECT_EQ(T->Like, LikeStatus::Like);
    EXPECT_EQ(T->FeedbackAddToken, "ADD_TOK");
    EXPECT_EQ(T->FeedbackRemoveToken, "REMOVE_TOK");
    EXPECT_TRUE(T->bIsAvailable);
    EXPECT_FALSE(Renderers::ParseListItemAsTrack(SongRow("x2", "Gone", true)["musicResponsiveListItemRenderer"])->bIsAvailable);
}

TEST(Renderers, TwoRowTileAndSingleDetection) {
    const auto Album = Renderers::ParseTwoRowItem(AlbumTile("LP", "MPREb_1", "Album")["musicTwoRowItemRenderer"]);
    ASSERT_TRUE(Album);
    EXPECT_EQ(Album->Kind, ItemKind::Album);
    EXPECT_EQ(Album->Year, "2024");
    EXPECT_EQ(Album->Artists.at(0).Name, "Artist A");
    const auto Single = Renderers::ParseTwoRowItem(AlbumTile("Hit", "MPREb_2", "Single")["musicTwoRowItemRenderer"]);
    EXPECT_EQ(Single->Kind, ItemKind::Single);
}

namespace {
    json LoadFixture(const char* Name) {
        std::ifstream File(std::string(YTM_TEST_FIXTURES_DIR) + "/synthetic/" + Name, std::ios::binary);
        return json::parse(File);
    }
} // namespace

TEST(Pages, HomeShelfPageWithCarouselsChipsAndContinuation) {
    const auto Page = Pages::ParseShelfPage(LoadFixture("home.json"));
    ASSERT_TRUE(Page) << Page.error().ToString();
    ASSERT_EQ(Page->Shelves.size(), 2u);
    EXPECT_EQ(Page->Shelves[0].Title, "Listen again");
    EXPECT_EQ(Page->Shelves[0].Cards.size(), 1u);
    EXPECT_EQ(Page->Shelves[0].Cards[0].Year, "2024");
    EXPECT_EQ(Page->Shelves[0].Tracks.size(), 1u);
    EXPECT_EQ(Page->Shelves[1].Tracks.at(0).VideoId, "bbbbbbbbbbb");
    ASSERT_EQ(Page->Chips.size(), 1u);
    EXPECT_EQ(Page->Chips[0].second, "RELAXPARAMS");
    EXPECT_EQ(Page->ContinuationToken, "NEXTPAGE");
}

TEST(Pages, OwnedPlaylistPage) {
    const auto P = Pages::ParsePlaylist(LoadFixture("playlist_owned.json"), "VLPL123");
    ASSERT_TRUE(P) << P.error().ToString();
    EXPECT_EQ(P->Id, "PL123");
    EXPECT_EQ(P->Title, "Road Trip");
    EXPECT_TRUE(P->bOwned);
    EXPECT_EQ(P->Privacy, "PRIVATE");
    EXPECT_EQ(P->TrackCount, 1204);
    ASSERT_EQ(P->Tracks.size(), 2u);
    EXPECT_EQ(P->Tracks[1].SetVideoId, "S2");
    EXPECT_EQ(P->ContinuationToken, "MORE");
}

TEST(Pages, AlbumTracksInheritHeader) {
    const auto A = Pages::ParseAlbum(LoadFixture("album.json"), "MPREb_great");
    ASSERT_TRUE(A) << A.error().ToString();
    EXPECT_EQ(A->Year, "2023");
    EXPECT_EQ(A->TrackCount, 12);
    EXPECT_EQ(A->DurationLabel, "41 minutes");
    EXPECT_EQ(A->AudioPlaylistId, "OLAK5uy_x");
    ASSERT_EQ(A->Tracks.size(), 1u);
    EXPECT_EQ(A->Tracks[0].DurationSeconds, 201);
    EXPECT_EQ(A->Tracks[0].Album.Name, "Great Album");
    EXPECT_EQ(A->Tracks[0].ThumbnailUrl, "cover");
    EXPECT_EQ(A->Tracks[0].Artists.at(0).Name, "Artist A");
}

TEST(Pages, WatchNextQueueCounterpartsAndTabs) {
    const auto W = Pages::ParseWatchNext(LoadFixture("watch_next.json"));
    ASSERT_TRUE(W) << W.error().ToString();
    ASSERT_EQ(W->Queue.size(), 1u);
    EXPECT_EQ(W->Queue[0].DurationSeconds, 120);
    EXPECT_EQ(W->Queue[0].Album.Id, "MPREb_a");
    EXPECT_EQ(W->PlaylistId, "RDAMVMsong");
    EXPECT_EQ(W->LyricsBrowseId, "MPLYt_abc");
    EXPECT_EQ(W->RelatedBrowseId, "MPTRt_def");
    ASSERT_EQ(W->Counterparts.size(), 1u);
    EXPECT_EQ(W->Counterparts[0].second, "video222222");
}
TEST(Pages, ContinuationBothForms) {
    const json Legacy = {{"continuationContents", {{"musicPlaylistShelfContinuation", {{"contents", json::array({SongRow("ccccccccccc", "C")})},
        {"continuations", json::array({{{"nextContinuationData", {{"continuation", "AGAIN"}}}}})}}}}}};
    const auto A = Pages::ParseContinuation(Legacy);
    ASSERT_TRUE(A);
    EXPECT_EQ(A->Shelves.at(0).Tracks.size(), 1u);
    EXPECT_EQ(A->ContinuationToken, "AGAIN");

    const json Modern = {{"onResponseReceivedActions", json::array({{{"appendContinuationItemsAction", {{"continuationItems", json::array({SongRow("ddddddddddd", "D")})}}}}})}};
    const auto B = Pages::ParseContinuation(Modern);
    ASSERT_TRUE(B);
    EXPECT_EQ(B->Shelves.at(0).Tracks.at(0).VideoId, "ddddddddddd");
    EXPECT_FALSE(Pages::ParseContinuation(json::object()));
}

TEST(Pages, LyricsSuggestionsAndQueue) {
    const json Lyrics = json::parse(R"({"contents":{"sectionListRenderer":{"contents":[{"musicDescriptionShelfRenderer":{
        "description":{"runs":[{"text":"line one\nline two"}]},"footer":{"runs":[{"text":"Source: LyricFind"}]}}}]}}})");
    const auto L = Pages::ParseLyrics(Lyrics);
    ASSERT_TRUE(L);
    EXPECT_EQ(L->Source, "Source: LyricFind");
    EXPECT_FALSE(Pages::ParseLyrics(json::object())) << "no lyrics is not an error";

    const json Sugg = json::parse(R"({"contents":[{"searchSuggestionsSectionRenderer":{"contents":[
        {"historySuggestionRenderer":{"suggestion":{"runs":[{"text":"old "},{"text":"search"}]}}},
        {"searchSuggestionRenderer":{"suggestion":{"runs":[{"text":"new"}]}}}]}}]})");
    EXPECT_EQ(Pages::ParseSearchSuggestions(Sugg), (std::vector<std::string>{"old search", "new"}));

    const json Queue = json::parse(R"({"queueDatas":[{"content":{"playlistPanelVideoRenderer":{"videoId":"qqqqqqqqqqq","title":{"runs":[{"text":"Q"}]}}}}]})");
    EXPECT_EQ(Pages::ParseQueue(Queue).at(0).VideoId, "qqqqqqqqqqq");
}

TEST(Pages, MissingStructureIsParseErrorNotCrash) {
    EXPECT_FALSE(Pages::ParseShelfPage(json::object()));
    EXPECT_FALSE(Pages::ParsePlaylist(json::object(), "VLx"));
    EXPECT_FALSE(Pages::ParseAlbum(json::object(), "MPREb"));
    EXPECT_FALSE(Pages::ParseArtist(json::object(), "UC"));
    EXPECT_FALSE(Pages::ParseWatchNext(json::array()));
    EXPECT_FALSE(Pages::ParseSearch(json(42)));
}

// Mood/genre buttons: the browse params are an opaque token for opening the page, never
// display text (regression: they used to land in Card::Subtitle and showed up in the UI).
TEST(Renderers, MoodButtonKeepsParamsOutOfTheSubtitle) {
    const json Shelf = json::parse(R"({"gridRenderer": {"items": [{"musicNavigationButtonRenderer": {
        "buttonText": {"runs": [{"text": "Chill"}]},
        "clickCommand": {"browseEndpoint": {"browseId": "FEmusic_moods_and_genres_category", "params": "ggMPOg1uX1JPeUtwVk9vUmVvVlFl"}}}}]}})");
    const auto Parsed = Renderers::ParseShelf(Shelf);
    ASSERT_TRUE(Parsed);
    ASSERT_EQ(Parsed->Cards.size(), 1u);
    EXPECT_EQ(Parsed->Cards[0].Kind, ItemKind::Mood);
    EXPECT_EQ(Parsed->Cards[0].Title, "Chill");
    EXPECT_EQ(Parsed->Cards[0].BrowseParams, "ggMPOg1uX1JPeUtwVk9vUmVvVlFl");
    EXPECT_TRUE(Parsed->Cards[0].Subtitle.empty());
}

// Unfiltered search, late-2026 shape (synthetic, modelled on a signed-out capture): no category
// shelves, one itemSectionRenderer per mixed-type row. The rows are grouped by kind in order.
TEST(Pages, FlatSearchResultsAreGroupedByKind) {
    const json Response = json::parse(R"({"contents":{"tabbedSearchResultsRenderer":{"tabs":[{"tabRenderer":{"content":{"sectionListRenderer":{
      "contents":[
        {"itemSectionRenderer":{"contents":[{"musicResponsiveListItemRenderer":{
          "navigationEndpoint":{"browseEndpoint":{"browseId":"MPREb_album1","browseEndpointContextSupportedConfigs":{"browseEndpointContextMusicConfig":{"pageType":"MUSIC_PAGE_TYPE_ALBUM"}}}},
          "flexColumns":[{"musicResponsiveListItemFlexColumnRenderer":{"text":{"runs":[{"text":"Night Album"}]}}},
                         {"musicResponsiveListItemFlexColumnRenderer":{"text":{"runs":[{"text":"Album"},{"text":" • "},{"text":"Some Band","navigationEndpoint":{"browseEndpoint":{"browseId":"UCband"}}}]}}}]}}]}},
        {"itemSectionRenderer":{"contents":[{"musicResponsiveListItemRenderer":{
          "flexColumns":[{"musicResponsiveListItemFlexColumnRenderer":{"text":{"runs":[{"text":"First Song","navigationEndpoint":{"watchEndpoint":{"videoId":"song0000001"}}}]}}},
                         {"musicResponsiveListItemFlexColumnRenderer":{"text":{"runs":[{"text":"Song"},{"text":" • "},{"text":"Some Band","navigationEndpoint":{"browseEndpoint":{"browseId":"UCband"}}},{"text":" • "},{"text":"3:21"}]}}}]}}]}},
        {"itemSectionRenderer":{"contents":[{"musicResponsiveListItemRenderer":{
          "flexColumns":[{"musicResponsiveListItemFlexColumnRenderer":{"text":{"runs":[{"text":"A Video","navigationEndpoint":{"watchEndpoint":{"videoId":"video000001"}}}]}}},
                         {"musicResponsiveListItemFlexColumnRenderer":{"text":{"runs":[{"text":"Video"},{"text":" • "},{"text":"Someone"}]}}}]}}]}},
        {"itemSectionRenderer":{"contents":[{"musicResponsiveListItemRenderer":{
          "flexColumns":[{"musicResponsiveListItemFlexColumnRenderer":{"text":{"runs":[{"text":"Second Song","navigationEndpoint":{"watchEndpoint":{"videoId":"song0000002"}}}]}}},
                         {"musicResponsiveListItemFlexColumnRenderer":{"text":{"runs":[{"text":"Song"},{"text":" • "},{"text":"Other"}]}}}]}}]}}],
      "header":{"chipCloudRenderer":{"chips":[{"chipCloudChipRenderer":{"text":{"runs":[{"text":"Songs"}]},"navigationEndpoint":{"searchEndpoint":{"params":"pSongs"}}}}]}}
    }}}}]}}})");
    const auto R = Pages::ParseSearch(Response);
    ASSERT_TRUE(R);
    ASSERT_EQ(R->Page.Shelves.size(), 3u);
    EXPECT_EQ(R->Page.Shelves[0].Title, "Albums");
    ASSERT_EQ(R->Page.Shelves[0].Cards.size(), 1u);
    EXPECT_EQ(R->Page.Shelves[0].Cards[0].BrowseId, "MPREb_album1");
    EXPECT_EQ(R->Page.Shelves[1].Title, "Songs");
    ASSERT_EQ(R->Page.Shelves[1].Tracks.size(), 2u); // both songs, though a video sat between them
    EXPECT_EQ(R->Page.Shelves[1].Tracks[0].VideoId, "song0000001");
    EXPECT_EQ(R->Page.Shelves[1].Tracks[0].DurationSeconds, 201);
    EXPECT_EQ(R->Page.Shelves[2].Title, "Videos");
    EXPECT_EQ(R->Page.Chips.at(0).second, "pSongs");
}
