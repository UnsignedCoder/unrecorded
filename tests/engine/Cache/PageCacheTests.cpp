#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>

#include "engine/Public/Cache/PageCache.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;

namespace {
    std::filesystem::path Fresh(const char* Name) {
        const auto Dir = Testing::TestTempDir("ytm-page-cache-tests") / Name;
        std::filesystem::remove_all(Dir);
        std::filesystem::create_directories(Dir);
        return Dir;
    }

    ShelfPage HomePage(const std::string& Marker, const int Shelves = 3) {
        ShelfPage Page;
        Page.Title = "Home " + Marker;
        Page.ContinuationToken = "token-" + Marker;
        Page.Chips = {{"Relax", "p-relax"}, {"Energize", "p-energize"}};
        for (int S = 0; S < Shelves; ++S) {
            Shelf Row;
            Row.Title = "Shelf " + std::to_string(S);
            Row.MoreBrowseId = "VLPL" + std::to_string(S);
            for (int C = 0; C < 6; ++C) {
                Card Item;
                Item.Kind = ItemKind::Album;
                Item.Title = Marker + " album " + std::to_string(C);
                Item.BrowseId = "MPREb_" + std::to_string(S) + "_" + std::to_string(C);
                Item.Artists = {{"UC1", "Artist"}};
                Row.Cards.push_back(Item);
            }
            Track Song;
            Song.VideoId = "vid" + std::to_string(S);
            Song.Title = "Song";
            Row.Tracks.push_back(Song);
            Page.Shelves.push_back(Row);
        }
        return Page;
    }

    void WriteText(const std::filesystem::path& File, const std::string& Text) {
        std::ofstream(File, std::ios::binary) << Text;
    }
} // namespace

TEST(PageCache, RoundTripsThroughDisk) {
    const auto Dir = Fresh("roundtrip");
    const auto File = Dir / "pages.json";
    {
        PageCache Cache;
        EXPECT_EQ(Cache.Rebind(File), 0u);
        EXPECT_TRUE(Cache.Put(PageCache::KeyOf("FEmusic_home", ""), HomePage("a"), 1000, Cache.GetEpoch()));
        EXPECT_TRUE(Cache.Put(PageCache::KeyOf("FEmusic_home", "p-relax"), HomePage("relax"), 2000, Cache.GetEpoch()));
    }
    PageCache Again;
    EXPECT_EQ(Again.Rebind(File), 2u);
    const std::optional<CachedShelfPage> Home = Again.Get("FEmusic_home");
    ASSERT_TRUE(Home);
    EXPECT_EQ(Home->SavedAtMs, 1000);
    EXPECT_EQ(Home->Page.Title, "Home a");
    EXPECT_EQ(Home->Page.ContinuationToken, "token-a");
    ASSERT_EQ(Home->Page.Shelves.size(), 3u);
    EXPECT_EQ(Home->Page.Shelves[1].Cards[2].BrowseId, "MPREb_1_2");
    EXPECT_EQ(Home->Page.Shelves[1].Cards[2].Kind, ItemKind::Album);
    EXPECT_EQ(Home->Page.Shelves[1].Cards[2].Artists.front().Name, "Artist");
    EXPECT_EQ(Home->Page.Shelves[2].Tracks.front().VideoId, "vid2");
    EXPECT_EQ(Home->Page.Chips.size(), 2u);
    ASSERT_TRUE(Again.Get("FEmusic_home|p-relax"));
    EXPECT_FALSE(Again.Get("FEmusic_explore"));
}

TEST(PageCache, IdentitiesNeverSeeEachOthersPages) {
    const auto Dir = Fresh("identities");
    PageCache Cache;
    Cache.Rebind(Dir / "pages.json");
    ASSERT_TRUE(Cache.Put("FEmusic_home", HomePage("first account"), 1, Cache.GetEpoch()));
    Cache.Rebind(Dir / "pages.acct-2.json");
    EXPECT_FALSE(Cache.Get("FEmusic_home")) << "a switch drops the previous identity's pages from memory";
    ASSERT_TRUE(Cache.Put("FEmusic_home", HomePage("second account"), 2, Cache.GetEpoch()));
    Cache.Rebind(Dir / "pages.json");
    ASSERT_TRUE(Cache.Get("FEmusic_home"));
    EXPECT_EQ(Cache.Get("FEmusic_home")->Page.Title, "Home first account");
}

TEST(PageCache, AReplyFromBeforeASwitchIsDropped) {
    const auto Dir = Fresh("epoch");
    PageCache Cache;
    Cache.Rebind(Dir / "a.json");
    const std::uint64_t Started = Cache.GetEpoch();
    Cache.Rebind(Dir / "b.json"); // the account switched while the request ran
    EXPECT_FALSE(Cache.Put("FEmusic_home", HomePage("old account"), 5, Started));
    EXPECT_FALSE(Cache.Get("FEmusic_home"));
    EXPECT_FALSE(std::filesystem::exists(Dir / "b.json"));
}

TEST(PageCache, CorruptForeignOrOversizeFilesAreAMissNotACrash) {
    const auto Dir = Fresh("corrupt");
    const auto File = Dir / "pages.json";
    PageCache Cache;
    for (const std::string Text : {std::string("{not json"), std::string("[]"), std::string(R"({"version":2,"entries":[]})"),
                                   std::string(R"({"version":1,"entries":{}})"), std::string(R"({"version":1,"entries":[{"key":5,"saved_at_ms":1,"page":{}}]})"),
                                   std::string(R"({"version":1,"entries":[{"key":"k","saved_at_ms":-1,"page":{}}]})"),
                                   std::string(R"({"version":1,"entries":[{"key":"","saved_at_ms":1,"page":{}}]})"),
                                   std::string(R"({"version":1,"entries":[{"key":"k","saved_at_ms":1,"page":"x"}]})"), std::string(4096, '[')}) {
        WriteText(File, Text);
        EXPECT_EQ(Cache.Rebind(File), 0u) << Text.substr(0, 60);
        EXPECT_EQ(Cache.Size(), 0u);
    }
    // Wrong field types inside a page read as empty values, not exceptions.
    WriteText(File, R"({"version":1,"entries":[{"key":"k","saved_at_ms":1,"page":{"title":7,"shelves":[{"title":["x"],"cards":[{"kind":3,"title":"ok"}],"tracks":"no"}]}}]})");
    ASSERT_EQ(Cache.Rebind(File), 1u);
    const std::optional<CachedShelfPage> Page = Cache.Get("k");
    ASSERT_TRUE(Page);
    EXPECT_EQ(Page->Page.Title, "");
    ASSERT_EQ(Page->Page.Shelves.size(), 1u);
    EXPECT_EQ(Page->Page.Shelves[0].Cards[0].Title, "ok");
    EXPECT_EQ(Page->Page.Shelves[0].Cards[0].Kind, ItemKind::Unknown);

    // Over the byte bound: not even read.
    WriteText(File, std::string(PageCache::MaxFileBytes + 1, ' '));
    EXPECT_EQ(Cache.Rebind(File), 0u);
    // A page with more shelves than any real one: the whole file is refused.
    nlohmann::json Shelves = nlohmann::json::array();
    for (int I = 0; I < 200; ++I) {
        Shelves.push_back({{"title", "s"}});
    }
    WriteText(File, nlohmann::json{{"version", 1}, {"entries", {{{"key", "k"}, {"saved_at_ms", 1}, {"page", {{"shelves", Shelves}}}}}}}.dump());
    EXPECT_EQ(Cache.Rebind(File), 0u);
}

TEST(PageCache, KeepsTheNewestPagesWithinItsBounds) {
    const auto Dir = Fresh("bounds");
    const auto File = Dir / "pages.json";
    PageCache Cache;
    Cache.Rebind(File);
    for (int I = 0; I < static_cast<int>(PageCache::MaxEntries) + 6; ++I) {
        ASSERT_TRUE(Cache.Put("page" + std::to_string(I), HomePage(std::to_string(I), 1), 100 + I, Cache.GetEpoch()));
    }
    EXPECT_EQ(Cache.Size(), PageCache::MaxEntries);
    EXPECT_FALSE(Cache.Get("page0")) << "the least recently fetched page goes first";
    EXPECT_TRUE(Cache.Get("page" + std::to_string(PageCache::MaxEntries + 5)));
    EXPECT_LE(std::filesystem::file_size(File), PageCache::MaxFileBytes);

    // A single page over the per-page bound is not kept.
    ShelfPage Huge = HomePage("huge", 1);
    Huge.Shelves[0].Cards.assign(300, Card{.Kind = ItemKind::Album, .Title = std::string(4000, 'x')});
    EXPECT_FALSE(Cache.Put("huge", Huge, 999, Cache.GetEpoch()));
    EXPECT_FALSE(Cache.Get("huge"));

    PageCache Reloaded;
    EXPECT_EQ(Reloaded.Rebind(File), PageCache::MaxEntries);
}

TEST(PageCache, ClearForgetsAndDeletesTheFile) {
    const auto Dir = Fresh("clear");
    const auto File = Dir / "pages.json";
    PageCache Cache;
    Cache.Rebind(File);
    ASSERT_TRUE(Cache.Put("FEmusic_home", HomePage("a"), 1, Cache.GetEpoch()));
    ASSERT_TRUE(std::filesystem::exists(File));
    const std::uint64_t Before = Cache.GetEpoch();
    Cache.Clear();
    EXPECT_FALSE(Cache.Get("FEmusic_home"));
    EXPECT_FALSE(std::filesystem::exists(File));
    EXPECT_FALSE(Cache.Put("FEmusic_home", HomePage("late"), 2, Before)) << "a reply from before the sign-out is dropped";
}

TEST(PageCache, AColdStartReadsAFullCacheQuickly) {
    const auto Dir = Fresh("timing");
    const auto File = Dir / "pages.json";
    {
        PageCache Cache;
        Cache.Rebind(File);
        // Home, Explore, a few chips and moods: 8 pages of 14 shelves with 15 cards each.
        for (int P = 0; P < 8; ++P) {
            ShelfPage Page = HomePage("page" + std::to_string(P), 14);
            for (Shelf& S : Page.Shelves) {
                while (S.Cards.size() < 15) {
                    S.Cards.push_back(S.Cards.front());
                }
            }
            ASSERT_TRUE(Cache.Put("page" + std::to_string(P), Page, 100 + P, Cache.GetEpoch()));
        }
    }
    const auto Bytes = std::filesystem::file_size(File);
    PageCache Cold;
    const auto Start = std::chrono::steady_clock::now();
    EXPECT_EQ(Cold.Rebind(File), 8u);
    const double Ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - Start).count();
    std::printf("[ PageCache ] cold start: 8 pages, %llu bytes, read and validated in %.2f ms\n", static_cast<unsigned long long>(Bytes), Ms);
    EXPECT_LT(Ms, 500.0) << "debug build budget";
}

TEST(PageCache, AReaderWaitsForTheStartupLoadOnAWorker) {
    const auto Dir = Fresh("startup");
    const auto File = Dir / "pages.json";
    {
        PageCache Cache;
        Cache.Rebind(File);
        ASSERT_TRUE(Cache.Put("FEmusic_home", HomePage("cold"), 7, Cache.GetEpoch()));
    }
    PageCache Cache;
    const std::uint64_t Epoch = Cache.BeginRebind(File); // Engine::Create
    std::jthread Worker([&Cache, Epoch] {
        std::this_thread::sleep_for(std::chrono::milliseconds{50}); // the pool picks the load up a moment later
        Cache.FinishLoad(Epoch);
    });
    const std::optional<CachedShelfPage> Home = Cache.Get("FEmusic_home"); // the UI's first Home, on the GUI thread
    ASSERT_TRUE(Home) << "a reader that comes before the load waits for it";
    EXPECT_EQ(Home->Page.Title, "Home cold");

    // A switch while the startup load runs: the old load lands nowhere.
    PageCache Racing;
    const std::uint64_t Old = Racing.BeginRebind(File);
    Racing.Rebind(Dir / "other.json");
    EXPECT_EQ(Racing.FinishLoad(Old), 0u);
    EXPECT_FALSE(Racing.Get("FEmusic_home"));
}

TEST(PageCache, MemoryOnlyWithoutAFile) {
    PageCache Cache;
    Cache.Rebind({});
    EXPECT_TRUE(Cache.Put("FEmusic_home", HomePage("a"), 1, Cache.GetEpoch()));
    EXPECT_TRUE(Cache.Get("FEmusic_home"));
}
