#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>

#include "engine/Public/Cache/DetailPageCache.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;

// ADR-0211: albums and artists on disk, per identity, bounded, versioned, validated on load.
namespace {
    std::filesystem::path Fresh(const char* Name) {
        const auto Dir = Testing::TestTempDir("ytm-detail-cache-tests") / Name;
        std::filesystem::remove_all(Dir);
        std::filesystem::create_directories(Dir);
        return Dir;
    }

    Album MakeAlbum(const std::string& Id, const int Tracks = 12) {
        Album A;
        A.BrowseId = Id;
        A.AudioPlaylistId = "OLAK5uy_" + Id;
        A.Title = "Album " + Id;
        A.Type = "Album";
        A.Year = "2024";
        A.Artists = {{"UC1", "Artist"}};
        A.ThumbnailUrl = "https://lh3.googleusercontent.com/" + Id + "=w544-h544-l90-rj";
        A.TrackCount = Tracks;
        A.DurationLabel = "40 minutes";
        A.bInLibrary = true;
        for (int I = 0; I < Tracks; ++I) {
            Track T;
            T.VideoId = Id.substr(0, 4) + "vid" + std::to_string(I);
            T.Title = "Song " + std::to_string(I);
            T.DurationSeconds = 180 + I;
            T.Like = I == 0 ? LikeStatus::Like : LikeStatus::Indifferent;
            T.FeedbackAddToken = "add-" + std::to_string(I);
            A.Tracks.push_back(T);
        }
        Shelf More;
        More.Title = "Other versions";
        Card C;
        C.Kind = ItemKind::Album;
        C.BrowseId = "MPREb_other";
        C.Title = "Deluxe";
        More.Cards.push_back(C);
        A.MoreShelves.push_back(More);
        return A;
    }

    Artist MakeArtist(const std::string& Id) {
        Artist A;
        A.ChannelId = Id;
        A.Name = "Artist " + Id;
        A.ThumbnailUrl = "https://yt3.googleusercontent.com/" + Id + "=w544-h544-p-l90-rj";
        A.SubscriberCountText = "1.2M subscribers";
        A.MonthlyListenersText = "3M monthly audience";
        A.ShuffleId = "RDAO" + Id;
        A.RadioId = "RDEM" + Id;
        A.SubscribeParams = "EgIIAhgA";
        for (int S = 0; S < 4; ++S) {
            Shelf Row;
            Row.Title = "Shelf " + std::to_string(S);
            Row.MoreBrowseId = "MPAD" + Id;
            Row.MoreBrowseParams = "ggMIegYIAhoCAQI%3D";
            for (int C = 0; C < 8; ++C) {
                Card Item;
                Item.Kind = ItemKind::Album;
                Item.BrowseId = "MPREb_" + std::to_string(S) + std::to_string(C);
                Item.Title = "Release " + std::to_string(C);
                Row.Cards.push_back(Item);
            }
            A.Shelves.push_back(Row);
        }
        return A;
    }

    void WriteText(const std::filesystem::path& File, const std::string& Text) {
        std::ofstream(File, std::ios::binary) << Text;
    }
} // namespace

TEST(DetailPageCache, RoundTripsAlbumsAndArtistsThroughDisk) {
    const auto File = Fresh("roundtrip") / "details.json";
    {
        DetailPageCache Cache;
        EXPECT_EQ(Cache.Rebind(File), 0u);
        ASSERT_TRUE(Cache.PutAlbum(MakeAlbum("MPREb_a"), 1000, Cache.GetEpoch()));
        ASSERT_TRUE(Cache.PutArtist(MakeArtist("UCa"), 2000, Cache.GetEpoch()));
    }
    DetailPageCache Reloaded;
    EXPECT_EQ(Reloaded.Rebind(File), 2u);
    const std::optional<CachedAlbum> A = Reloaded.GetAlbum("MPREb_a");
    ASSERT_TRUE(A);
    EXPECT_EQ(A->SavedAtMs, 1000);
    EXPECT_EQ(A->Value.Title, "Album MPREb_a");
    EXPECT_EQ(A->Value.AudioPlaylistId, "OLAK5uy_MPREb_a");
    ASSERT_EQ(A->Value.Tracks.size(), 12u);
    EXPECT_EQ(A->Value.Tracks[0].Like, LikeStatus::Like);
    EXPECT_EQ(A->Value.Tracks[3].FeedbackAddToken, "add-3");
    EXPECT_TRUE(A->Value.bInLibrary);
    ASSERT_EQ(A->Value.MoreShelves.size(), 1u);
    EXPECT_EQ(A->Value.MoreShelves[0].Cards[0].BrowseId, "MPREb_other");
    const std::optional<CachedArtist> R = Reloaded.GetArtist("UCa");
    ASSERT_TRUE(R);
    EXPECT_EQ(R->SavedAtMs, 2000);
    EXPECT_EQ(R->Value.Name, "Artist UCa");
    EXPECT_EQ(R->Value.SubscribeParams, "EgIIAhgA"); // the subscribe button still works from a disk copy
    EXPECT_EQ(R->Value.MonthlyListenersText, "3M monthly audience");
    ASSERT_EQ(R->Value.Shelves.size(), 4u);
    EXPECT_EQ(R->Value.Shelves[2].MoreBrowseParams, "ggMIegYIAhoCAQI%3D");
    EXPECT_FALSE(Reloaded.GetAlbum("MPREb_missing"));
}

TEST(DetailPageCache, KeepsOnlyTheNewestWithinItsBounds) {
    const auto File = Fresh("bounds") / "details.json";
    DetailPageCache Cache;
    Cache.Rebind(File);
    for (std::size_t I = 0; I < DetailPageCache::MaxAlbums + 5; ++I) {
        ASSERT_TRUE(Cache.PutAlbum(MakeAlbum("MPREb_" + std::to_string(I), 2), static_cast<std::int64_t>(I + 1), Cache.GetEpoch()));
    }
    for (std::size_t I = 0; I < DetailPageCache::MaxArtists + 3; ++I) {
        ASSERT_TRUE(Cache.PutArtist(MakeArtist("UC" + std::to_string(I)), static_cast<std::int64_t>(I + 1), Cache.GetEpoch()));
    }
    EXPECT_EQ(Cache.AlbumCount(), DetailPageCache::MaxAlbums);
    EXPECT_EQ(Cache.ArtistCount(), DetailPageCache::MaxArtists);
    EXPECT_FALSE(Cache.GetAlbum("MPREb_0")) << "the least recently fetched went first";
    EXPECT_TRUE(Cache.GetAlbum("MPREb_" + std::to_string(DetailPageCache::MaxAlbums + 4)));
    EXPECT_FALSE(Cache.GetArtist("UC0"));
    EXPECT_LE(std::filesystem::file_size(File), DetailPageCache::MaxFileBytes);
}

TEST(DetailPageCache, RefusesOversizeEntriesAndMissingIds) {
    DetailPageCache Cache;
    Cache.Rebind({});
    Album Huge = MakeAlbum("MPREb_huge", 10);
    Huge.Description.assign(DetailPageCache::MaxEntryBytes, 'x');
    EXPECT_FALSE(Cache.PutAlbum(Huge, 1, Cache.GetEpoch()));
    EXPECT_FALSE(Cache.PutAlbum(MakeAlbum("", 1), 1, Cache.GetEpoch()));
    EXPECT_FALSE(Cache.PutArtist(MakeArtist(""), 1, Cache.GetEpoch()));
    EXPECT_EQ(Cache.AlbumCount(), 0u);
}

TEST(DetailPageCache, DropsWritesFromBeforeASwitchAndClearDeletesTheFile) {
    const auto Dir = Fresh("switch");
    DetailPageCache Cache;
    Cache.Rebind(Dir / "details.json");
    const std::uint64_t Before = Cache.GetEpoch();
    ASSERT_TRUE(Cache.PutArtist(MakeArtist("UCmine"), 5, Before));
    Cache.Rebind(Dir / "details-other.json"); // another identity
    EXPECT_FALSE(Cache.GetArtist("UCmine")) << "nothing of the previous identity survives a switch";
    EXPECT_FALSE(Cache.PutAlbum(MakeAlbum("MPREb_late"), 6, Before)) << "a reply from before the switch is dropped";
    ASSERT_TRUE(Cache.PutAlbum(MakeAlbum("MPREb_new"), 7, Cache.GetEpoch()));
    ASSERT_TRUE(std::filesystem::exists(Dir / "details-other.json"));
    Cache.Clear();
    EXPECT_FALSE(std::filesystem::exists(Dir / "details-other.json"));
    EXPECT_EQ(Cache.AlbumCount(), 0u);
    EXPECT_TRUE(std::filesystem::exists(Dir / "details.json")) << "the other identity's file is its own";
}

TEST(DetailPageCache, ASubscribeIsPatchedIntoTheCachedArtistKeepingItsStamp) {
    DetailPageCache Cache;
    Cache.Rebind({});
    ASSERT_TRUE(Cache.PutArtist(MakeArtist("UCs"), 1234, Cache.GetEpoch()));
    Cache.PatchArtistSubscribed("UCs", true);
    Cache.PatchArtistSubscribed("UCnotcached", true);
    const std::optional<CachedArtist> A = Cache.GetArtist("UCs");
    ASSERT_TRUE(A);
    EXPECT_TRUE(A->Value.bSubscribed);
    EXPECT_EQ(A->SavedAtMs, 1234) << "still refreshed on schedule";
    EXPECT_FALSE(Cache.GetArtist("UCnotcached"));
}

TEST(DetailPageCache, AnythingButTheExactShapeIsAMiss) {
    const auto Dir = Fresh("invalid");
    const auto File = Dir / "details.json";
    const auto Expect = [&](const std::string& Text, const char* Why) {
        WriteText(File, Text);
        DetailPageCache Cache;
        EXPECT_EQ(Cache.Rebind(File), 0u) << Why;
    };
    Expect("", "empty");
    Expect("not json", "not JSON");
    Expect("[]", "not an object");
    Expect(R"({"version":2,"albums":[]})", "another version");
    Expect(R"({"version":"1","albums":[]})", "version of the wrong type");
    Expect(R"({"version":1,"albums":{}})", "albums not a list");
    Expect(R"({"version":1,"albums":[{"saved_at_ms":1}]})", "entry without a value");
    Expect(R"({"version":1,"albums":[{"saved_at_ms":-1,"value":{"browse_id":"MPREb_x"}}]})", "negative stamp");
    Expect(R"({"version":1,"albums":[{"saved_at_ms":1,"value":{"title":"no id"}}]})", "album without an id");
    Expect(R"({"version":1,"artists":[{"saved_at_ms":1,"value":{"channel_id":7}}]})", "id of the wrong type");
    std::string Deep = R"({"version":1,"albums":[{"saved_at_ms":1,"value":{"browse_id":"MPREb_x","tracks":)";
    for (int I = 0; I < 40; ++I) Deep += "[";
    for (int I = 0; I < 40; ++I) Deep += "]";
    Deep += "}}]}";
    Expect(Deep, "nested past the depth limit");
    nlohmann::json TooMany = {{"version", 1}, {"albums", nlohmann::json::array()}};
    for (std::size_t I = 0; I <= DetailPageCache::MaxAlbums; ++I) {
        TooMany["albums"].push_back({{"saved_at_ms", 1}, {"value", {{"browse_id", "MPREb_" + std::to_string(I)}}}});
    }
    Expect(TooMany.dump(), "more albums than the bound");
    // Wrong field types inside a valid entry read as empty, never throw.
    WriteText(File, R"({"version":1,"albums":[{"saved_at_ms":1,"value":{"browse_id":"MPREb_x","title":5,"tracks":"no","explicit":"yes","track_count":"9"}}]})");
    DetailPageCache Cache;
    ASSERT_EQ(Cache.Rebind(File), 1u);
    const std::optional<CachedAlbum> A = Cache.GetAlbum("MPREb_x");
    ASSERT_TRUE(A);
    EXPECT_TRUE(A->Value.Title.empty());
    EXPECT_TRUE(A->Value.Tracks.empty());
    EXPECT_EQ(A->Value.TrackCount, 0);
}

TEST(DetailPageCache, AReaderWaitsForTheStartupLoad) {
    const auto File = Fresh("startup") / "details.json";
    {
        DetailPageCache Writer;
        Writer.Rebind(File);
        ASSERT_TRUE(Writer.PutAlbum(MakeAlbum("MPREb_s"), 1, Writer.GetEpoch()));
    }
    DetailPageCache Cache;
    const std::uint64_t Epoch = Cache.BeginRebind(File);
    std::thread Loader([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        Cache.FinishLoad(Epoch);
    });
    EXPECT_TRUE(Cache.GetAlbum("MPREb_s")) << "the first open gets its copy";
    Loader.join();
}
