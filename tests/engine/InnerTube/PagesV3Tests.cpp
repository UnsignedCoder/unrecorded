#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
#include <mutex>

#include <nlohmann/json.hpp>

#include "engine/Public/Cache/AudioCacheManager.h"
#include "engine/Public/Cache/OfflineDownloader.h"
#include "engine/Public/InnerTube/Parsers/Pages.h"
#include "tests/common/FakeDownloadSource.h"
#include "tests/common/TestTempDir.h"
#include "tests/common/SecretStorage.h"

using namespace unsignedhx;
using nlohmann::json;

// Phase 7 page data (Engine API v3): charts country picker, playlist duration/curator, album
// "more" carousels, artist monthly audience and "See all" params, and offline downloads.
// Synthetic shapes copied from signed-out WEB_REMIX responses recorded on 2026-11-26.

namespace {
    json Runs(std::initializer_list<const char*> Texts) {
        json Out = json::array();
        for (const char* T : Texts) {
            Out.push_back({{"text", T}});
        }
        return {{"runs", Out}};
    }

    json BrowseRun(const char* Text, const char* BrowseId, const char* Params) {
        return {{"runs", json::array({{{"text", Text}, {"navigationEndpoint", {{"browseEndpoint", {{"browseId", BrowseId}, {"params", Params}}}}}}})}};
    }

    json Tile(const char* Title, const char* BrowseId) {
        return {{"musicTwoRowItemRenderer",
                 {{"title", Runs({Title})},
                  {"navigationEndpoint", {{"browseEndpoint", {{"browseId", BrowseId},
                      {"browseEndpointContextSupportedConfigs", {{"browseEndpointContextMusicConfig", {{"pageType", "MUSIC_PAGE_TYPE_ALBUM"}}}}}}}}}}}};
    }

    json Carousel(json Header, json Items) {
        return {{"musicCarouselShelfRenderer", {{"header", {{"musicCarouselShelfBasicHeaderRenderer", std::move(Header)}}}, {"contents", std::move(Items)}}}};
    }

    json SingleColumn(json Contents) {
        return {{"contents", {{"singleColumnBrowseResultsRenderer", {{"tabs", json::array({{{"tabRenderer", {{"content", {{"sectionListRenderer", {{"contents", std::move(Contents)}}}}}}}}})}}}}}};
    }

    json Choice(const char* Key, const char* Code) {
        return {{"entityKey", Key}, {"payload", {{"musicFormBooleanChoice", {{"id", Key}, {"opaqueToken", Code}, {"selected", false}}}}}};
    }

    json Option(const char* Name, const char* Key) {
        return {{"musicMultiSelectMenuItemRenderer", {{"title", Runs({Name})}, {"formItemEntityKey", Key}}}};
    }
} // namespace

TEST(PagesV3, ChartsCountryPickerPairsNamesWithCodes) {
    json Picker = {{"title", Runs({"United States"})},
                   {"menu", {{"musicMultiSelectMenuRenderer", {{"options", json::array({Option("Nigeria", "kNG"), Option("Global", "kZZ"),
                                                                                         Option("United States", "kUS"), Option("Broken", "kXX")})}}}}}};
    json Response = SingleColumn(json::array({{{"musicShelfRenderer",
        {{"subheaders", json::array({{{"musicSideAlignedItemRenderer", {{"startItems", json::array({{{"musicSortFilterButtonRenderer", Picker}}})}}}}})}}}}}));
    Response["frameworkUpdates"] = {{"entityBatchUpdate", {{"mutations", json::array({
        {{"entityKey", "form"}, {"payload", {{"musicForm", json::object()}}}},
        Choice("kNG", "NG"), Choice("kZZ", "ZZ"), Choice("kUS", "US"),
        Choice("kXX", "x-evil"), // not a country code: dropped, so the option is dropped too
    })}}}};
    const auto Page = Pages::ParseShelfPage(Response);
    ASSERT_TRUE(Page) << Page.error().ToString();
    ASSERT_EQ(Page->Countries.size(), 3u);
    EXPECT_EQ(Page->Countries[0], (std::pair<std::string, std::string>{"Nigeria", "NG"}));
    EXPECT_EQ(Page->Countries[1].second, "ZZ");
    EXPECT_EQ(Page->Country, "US");
}

TEST(PagesV3, ShelfSeeAllKeepsItsParams) {
    const json Header = {{"title", BrowseRun("Singles & EPs", "MPADUC1", "DISCOGRAPHY")}};
    const auto Page = Pages::ParseShelfPage(SingleColumn(json::array({Carousel(Header, json::array({Tile("One", "MPREb_1")}))})));
    ASSERT_TRUE(Page);
    ASSERT_EQ(Page->Shelves.size(), 1u);
    EXPECT_EQ(Page->Shelves[0].MoreBrowseId, "MPADUC1");
    EXPECT_EQ(Page->Shelves[0].MoreBrowseParams, "DISCOGRAPHY");
}

TEST(PagesV3, ArtistMonthlyAudience) {
    json Response = SingleColumn(json::array());
    Response["header"] = {{"musicImmersiveHeaderRenderer", {{"title", Runs({"Artist"})}, {"monthlyListenerCount", Runs({"635M monthly audience"})},
                                                            {"subscriptionButton", {{"subscribeButtonRenderer", {{"subscriberCountText", Runs({"7.6M"})}}}}}}}};
    const auto A = Pages::ParseArtist(Response, "UC1");
    ASSERT_TRUE(A) << A.error().ToString();
    EXPECT_EQ(A->MonthlyListenersText, "635M monthly audience");
    EXPECT_EQ(A->SubscriberCountText, "7.6M");
}

TEST(PagesV3, EditorialPlaylistCuratorYearAndDuration) {
    const json Header = {{"musicResponsiveHeaderRenderer",
                          {{"title", Runs({"Afrobeats Hits"})},
                           {"subtitle", Runs({"Playlist", " \xE2\x80\xA2 ", "2026"})},
                           {"secondSubtitle", Runs({"55 songs", " \xE2\x80\xA2 ", "3 hours, 15 minutes"})},
                           {"facepile", {{"avatarStackViewModel", {{"text", {{"content", "YouTube Music"}}}}}}}}}};
    const json Response = {{"contents", {{"twoColumnBrowseResultsRenderer",
        {{"tabs", json::array({{{"tabRenderer", {{"content", {{"sectionListRenderer", {{"contents", json::array({Header})}}}}}}}}})},
         {"secondaryContents", {{"sectionListRenderer", {{"contents", json::array({{{"musicPlaylistShelfRenderer", {{"contents", json::array()}}}}})}}}}}}}}}};
    const auto P = Pages::ParsePlaylist(Response, "VLRDCLAK1");
    ASSERT_TRUE(P) << P.error().ToString();
    EXPECT_EQ(P->Author, "YouTube Music");
    EXPECT_EQ(P->Year, "2026");
    EXPECT_EQ(P->DurationLabel, "3 hours, 15 minutes");
    EXPECT_EQ(P->TrackCount, 55);
}

// Recorded signed in on 2026-11-26 (a 427-track playlist): the header leads with a view count,
// and the shelf's continuation token sits in a commandExecutorCommand next to a "Reload for
// updates" popup. Both used to be misread: the count as 28 ("2.8k views") and no token at all,
// so only the first 100 tracks ever loaded.
TEST(PagesV3, PublicPlaylistSkipsViewsAndFindsTheWrappedContinuation) {
    const json Header = {{"musicEditablePlaylistDetailHeaderRenderer",
                          {{"header", {{"musicResponsiveHeaderRenderer",
                                        {{"title", Runs({"Mood Swings"})},
                                         {"subtitle", Runs({"Playlist", " \xE2\x80\xA2 ", "Unlisted", " \xE2\x80\xA2 ", "2026"})},
                                         {"secondSubtitle", Runs({"2.8k views", " \xE2\x80\xA2 ", "427 tracks", " \xE2\x80\xA2 ", "23 hours"})}}}}}}}};
    const json More = {{"continuationItemRenderer",
                        {{"trigger", "CONTINUATION_TRIGGER_ON_ITEM_PRESCAN_VISIBLE"},
                         {"continuationEndpoint",
                          {{"commandExecutorCommand",
                            {{"commands", json::array({{{"playlistVotingRefreshPopupCommand", {{"command", json::object()}}}},
                                                       {{"continuationCommand", {{"request", "CONTINUATION_REQUEST_TYPE_BROWSE"}, {"token", "NEXT100"}}}}})}}}}}}}};
    const json Response = {{"contents", {{"twoColumnBrowseResultsRenderer",
        {{"tabs", json::array({{{"tabRenderer", {{"content", {{"sectionListRenderer", {{"contents", json::array({Header})}}}}}}}}})},
         {"secondaryContents", {{"sectionListRenderer", {{"contents", json::array({{{"musicPlaylistShelfRenderer", {{"contents", json::array({More})}}}}})}}}}}}}}}};
    const auto P = Pages::ParsePlaylist(Response, "VLPLmood");
    ASSERT_TRUE(P) << P.error().ToString();
    EXPECT_EQ(P->TrackCount, 427);
    EXPECT_EQ(P->DurationLabel, "23 hours");
    EXPECT_EQ(P->Privacy, "UNLISTED");
    EXPECT_EQ(P->ContinuationToken, "NEXT100");

    // The same wrapped token at the end of a continuation batch chains to the next one.
    const json Batch = {{"onResponseReceivedActions", json::array({{{"appendContinuationItemsAction", {{"continuationItems", json::array({More})}}}}})}};
    const auto B = Pages::ParseContinuation(Batch);
    ASSERT_TRUE(B);
    EXPECT_EQ(B->ContinuationToken, "NEXT100");
}

TEST(PagesV3, AlbumKeepsTheCarouselsUnderItsTracks) {
    const json Header = {{"musicResponsiveHeaderRenderer", {{"title", Runs({"Album"})}, {"subtitle", Runs({"Album", " \xE2\x80\xA2 ", "2022"})}}}};
    const json Response = {{"contents", {{"twoColumnBrowseResultsRenderer",
        {{"tabs", json::array({{{"tabRenderer", {{"content", {{"sectionListRenderer", {{"contents", json::array({Header})}}}}}}}}})},
         {"secondaryContents", {{"sectionListRenderer", {{"contents", json::array({{{"musicShelfRenderer", {{"contents", json::array()}}}},
                                                                                   Carousel({{"title", Runs({"Releases for you"})}}, json::array({Tile("Other", "MPREb_2")}))})}}}}}}}}}};
    const auto A = Pages::ParseAlbum(Response, "MPREb_1");
    ASSERT_TRUE(A) << A.error().ToString();
    ASSERT_EQ(A->MoreShelves.size(), 1u);
    EXPECT_EQ(A->MoreShelves[0].Title, "Releases for you");
    EXPECT_EQ(A->MoreShelves[0].Cards.at(0).BrowseId, "MPREb_2");
}

TEST(OfflineDownloader, DownloadsPinsSkipsDuplicatesAndReportsFailures) {
    YTM_SKIP_WITHOUT_SECRET_STORAGE();
    const auto Dir = Testing::TestTempDir("ytm-cache-tests") / "offline";
    std::filesystem::remove_all(Dir);
    auto Cache = AudioCacheManager::Create(Dir / "audio", Dir / "key.bin", 64ull * 1024 * 1024);
    ASSERT_TRUE(Cache) << Cache.error().ToString();
    // One track is already in the cache (played earlier): it must be pinned, not fetched again.
    const std::vector<std::uint8_t> Bytes(4096, 0x5A);
    ASSERT_TRUE((*Cache)->Store("cachedTrack", Bytes, 140));

    std::atomic<int> Fetches{0};
    std::vector<DownloadProgress> Seen;
    std::mutex SeenMutex;
    OfflineDownloader Downloads(
        **Cache,
        [&](const std::string& Id, const std::stop_token&) -> Result<DownloadSource> {
            ++Fetches;
            if (Id == "brokenTrack") {
                return MakeError(ErrorCode::HttpError, "403");
            }
            return Testing::SourceOf(Bytes, 141);
        },
        {.OnProgress = [&](const DownloadProgress& P) {
            std::scoped_lock Lock(SeenMutex);
            Seen.push_back(P);
        }, .OnItem = {}});
    Downloads.Enqueue({{.VideoId = "newTrack001"}, {.VideoId = "cachedTrack"}, {.VideoId = "brokenTrack"}, {.VideoId = "newTrack001"}});
    Downloads.WaitIdle();

    EXPECT_EQ(Fetches.load(), 2); // duplicate dropped, cached one not fetched
    EXPECT_TRUE(Downloads.IsDownloaded("newTrack001"));
    EXPECT_TRUE(Downloads.IsDownloaded("cachedTrack"));
    EXPECT_FALSE(Downloads.IsDownloaded("brokenTrack"));
    {
        std::scoped_lock Lock(SeenMutex);
        ASSERT_FALSE(Seen.empty());
        const DownloadProgress& Last = Seen.back();
        EXPECT_TRUE(Last.bFinished);
        EXPECT_EQ(Last.Total, 3);
        EXPECT_EQ(Last.Done, 3);
        EXPECT_EQ(Last.Failed, 1);
        EXPECT_EQ(Last.Error, "403");
    }

    // Re-queueing pinned tracks does nothing; unpinning keeps the file as ordinary cache.
    Downloads.Enqueue({{.VideoId = "newTrack001"}});
    EXPECT_FALSE(Downloads.IsPending("newTrack001"));
    ASSERT_TRUE(Downloads.Unpin({"newTrack001"}));
    EXPECT_FALSE(Downloads.IsDownloaded("newTrack001"));
    EXPECT_TRUE((*Cache)->IsCached("newTrack001"));
}
