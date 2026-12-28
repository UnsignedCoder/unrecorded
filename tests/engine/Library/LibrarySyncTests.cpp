#include <gtest/gtest.h>

#include <atomic>
#include <fstream>
#include <future>
#include <map>
#include <span>
#include <thread>

#include <nlohmann/json.hpp>

#include "engine/Public/Library/LibraryCache.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;

namespace {
    Track MakeTrack(const std::string& Id) {
        Track T;
        T.VideoId = Id;
        T.Title = "Song " + Id;
        T.Artists.push_back({"UCx", "Artist"});
        return T;
    }

    /** In-memory library with request counting. */
    struct FakeLibrary final : ILibrarySource {
        std::map<std::string, Playlist> Lists;
        std::map<std::string, int> PlaylistFetches;

        void Put(const std::string& Id, const std::string& Title, int Count) {
            Playlist P;
            P.Id = Id;
            P.Title = Title;
            P.TrackCount = Count;
            for (int I = 0; I < Count; ++I) {
                std::string V = Id.substr(0, 4) + std::to_string(I);
                V.resize(11, '_');
                P.Tracks.push_back(MakeTrack(V));
            }
            Lists[Id] = P;
        }
        Result<std::vector<Card>> GetLibraryPlaylists(const std::stop_token&) override {
            std::vector<Card> Out;
            for (const auto& [Id, P] : Lists) {
                if (Id == "LM") { continue; }
                Card C;
                C.Kind = ItemKind::Playlist;
                C.Title = P.Title;
                C.BrowseId = "VL" + Id;
                C.Subtitle = "Playlist • " + std::to_string(P.TrackCount) + " songs";
                Out.push_back(C);
            }
            return Out;
        }
        Result<Playlist> GetPlaylist(const std::string& Id, const std::stop_token&) override {
            ++PlaylistFetches[Id];
            const auto It = Lists.find(Id);
            if (It == Lists.end()) { return MakeError(ErrorCode::NotFound, "no such playlist"); }
            return It->second;
        }
        Result<std::vector<Card>> GetLibraryAlbums(const std::stop_token&) override { return std::vector<Card>{}; }
        Result<std::vector<Card>> GetLibraryArtists(const std::stop_token&) override { return std::vector<Card>{}; }
        Result<std::vector<Card>> GetLibrarySubscriptions(const std::stop_token&) override { return std::vector<Card>{}; }
    };

    std::filesystem::path FreshFile() {
        const auto Dir = Testing::TestTempDir("ytm-library-tests");
        std::filesystem::create_directories(Dir);
        const auto Path = Dir / ("metadata_" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + "_" +
                                 ::testing::UnitTest::GetInstance()->current_test_info()->name() + ".json");
        std::filesystem::remove(Path);
        return Path;
    }
} // namespace

TEST(LibraryCache, FirstRunHasNoCacheThenSyncPersistsAndWarmStarts) {
    const auto File = FreshFile();
    LibraryCacheManager Cache(File);
    EXPECT_EQ(Cache.LoadFromDisk().error().Code, ErrorCode::NotFound);
    EXPECT_TRUE(Cache.GetLibrary()->Playlists.empty()) << "never null: empty snapshot before first sync";

    FakeLibrary Lib;
    Lib.Put("LM", "Liked", 3);
    Lib.Put("PLroad", "Road Trip", 5);
    SyncService Sync(Lib, Cache);
    std::vector<SyncProgress> Progress;
    auto Fetched = Sync.RunOnce({}, [&](const SyncProgress& P) { Progress.push_back(P); });
    ASSERT_TRUE(Fetched) << Fetched.error().ToString();
    EXPECT_EQ(*Fetched, 2);
    EXPECT_FALSE(Progress.empty());
    ASSERT_TRUE(std::filesystem::exists(File));

    LibraryCacheManager Warm(File);
    ASSERT_TRUE(Warm.LoadFromDisk());
    const auto Snapshot = Warm.GetLibrary();
    ASSERT_NE(Snapshot->FindPlaylist("VLPLroad"), nullptr);
    EXPECT_EQ(Snapshot->FindPlaylist("PLroad")->Tracks.size(), 5u);
    EXPECT_EQ(Snapshot->FindPlaylist("LM")->Tracks.size(), 3u);
}

TEST(LibraryCache, IncrementalSyncSkipsUnchangedPlaylists) {
    const auto File = FreshFile();
    LibraryCacheManager Cache(File);
    FakeLibrary Lib;
    Lib.Put("LM", "Liked", 2);
    Lib.Put("PLaaa", "A", 4);
    Lib.Put("PLbbb", "B", 6);
    SyncService Sync(Lib, Cache);
    ASSERT_TRUE(Sync.RunOnce({}));
    Lib.PlaylistFetches.clear();

    Lib.Put("PLbbb", "B", 7); // one playlist changed
    auto Fetched = Sync.RunOnce({});
    ASSERT_TRUE(Fetched);
    EXPECT_EQ(Lib.PlaylistFetches["PLaaa"], 0) << "unchanged playlist reused, not re-fetched";
    EXPECT_EQ(Lib.PlaylistFetches["PLbbb"], 1);
    EXPECT_EQ(Lib.PlaylistFetches["LM"], 1) << "liked songs always refresh";
    EXPECT_EQ(Cache.GetLibrary()->FindPlaylist("PLbbb")->Tracks.size(), 7u);
}

TEST(LibraryCache, IncrementalSyncRefetchesACopyThatStoppedShort) {
    // Before the 2026-11-26 continuation fix every synced playlist stopped at 100 tracks while
    // keeping the listed count, so "count unchanged" kept the short copy forever.
    const auto File = FreshFile();
    LibraryCacheManager Cache(File);
    FakeLibrary Lib;
    Lib.Put("LM", "Liked", 1);
    Lib.Put("PLlong", "Long", 427);
    Lib.Put("PLgaps", "Gaps", 200);
    SyncService Sync(Lib, Cache);
    LibrarySnapshot Short;
    Short.Playlists.push_back(Lib.Lists["PLlong"]);
    Short.Playlists.back().Tracks.resize(100);
    Short.Playlists.push_back(Lib.Lists["PLgaps"]);
    Short.Playlists.back().Tracks.resize(198); // two unavailable tracks YTM counts but doesn't list
    ASSERT_TRUE(Cache.Publish(std::move(Short)));

    ASSERT_TRUE(Sync.RunOnce({}));
    EXPECT_EQ(Lib.PlaylistFetches["PLlong"], 1) << "short copy re-fetched";
    EXPECT_EQ(Cache.GetLibrary()->FindPlaylist("PLlong")->Tracks.size(), 427u);
    EXPECT_EQ(Lib.PlaylistFetches["PLgaps"], 0) << "a couple of missing tracks is not a short copy";
}

TEST(LibraryCache, IdenticalPublishIsANoOpAndCallbackFiresOnChange) {
    const auto File = FreshFile();
    LibraryCacheManager Cache(File);
    std::atomic<int> Updates{0};
    Cache.SetUpdatedCallback([&](std::shared_ptr<const LibrarySnapshot>) { ++Updates; });
    LibrarySnapshot S;
    Playlist P;
    P.Id = "LM";
    P.Title = "Liked";
    P.Tracks.push_back(MakeTrack("dQw4w9WgXcQ"));
    P.TrackCount = 1;
    S.Playlists.push_back(P);
    S.FetchedAtUnix = 100;
    EXPECT_TRUE(*Cache.Publish(S));
    S.FetchedAtUnix = 200; // only the timestamp differs
    EXPECT_FALSE(*Cache.Publish(S));
    EXPECT_EQ(Updates.load(), 1);
}

namespace {
    /** One liked song, fetched at FetchedAt. */
    LibrarySnapshot OneSongLibrary(const std::int64_t FetchedAt) {
        LibrarySnapshot S;
        Playlist P;
        P.Id = "LM";
        P.Title = "Liked";
        P.Tracks.push_back(MakeTrack("dQw4w9WgXcQ"));
        P.TrackCount = 1;
        S.Playlists.push_back(P);
        S.FetchedAtUnix = FetchedAt;
        return S;
    }

    std::string ReadText(const std::filesystem::path& File) {
        std::ifstream In(File, std::ios::binary);
        return {std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>()};
    }
} // namespace

TEST(LibraryCache, AnUnchangedLibraryAfterAWarmStartIsNotRewrittenOrRepublished) {
    // ADR-0235: the warm start hashed the file's text (with its fetched_at) while Publish hashes
    // with fetched_at = 0, so the first sync of every session rewrote the file and re-rendered the UI.
    const auto File = FreshFile();
    {
        LibraryCacheManager Cache(File);
        ASSERT_TRUE(*Cache.Publish(OneSongLibrary(100)));
    }
    const std::string Before = ReadText(File);
    LibraryCacheManager Warm(File);
    ASSERT_TRUE(Warm.LoadFromDisk());
    std::atomic<int> Updates{0};
    Warm.SetUpdatedCallback([&](std::shared_ptr<const LibrarySnapshot>) { ++Updates; });
    const Result<bool> Published = Warm.Publish(OneSongLibrary(200));
    ASSERT_TRUE(Published);
    EXPECT_FALSE(*Published) << "same library, only a newer fetch time";
    EXPECT_EQ(Updates.load(), 0);
    EXPECT_EQ(ReadText(File), Before) << "the file is not rewritten";
}

TEST(LibraryCache, ReadersNeverWaitForTheDiskWrite) {
    // ADR-0235: Publish held the snapshot mutex across the atomic file write (write, flush,
    // rename), so GetLibrary on the GUI thread waited for the disk.
    const auto File = FreshFile();
    LibraryCacheManager Cache(File);
    std::promise<void> Entered;
    std::promise<void> Release;
    std::shared_future<void> Released = Release.get_future().share();
    Cache.SetFileWriterForTests([&Entered, Released](const std::filesystem::path&, std::span<const std::uint8_t>) -> Result<void> {
        Entered.set_value();
        Released.wait(); // a slow disk
        return {};
    });
    std::thread Writer([&] { EXPECT_TRUE(*Cache.Publish(OneSongLibrary(1))); });
    Entered.get_future().wait();

    std::future<std::size_t> Read = std::async(std::launch::async, [&] { return Cache.GetLibrary()->Playlists.size(); });
    const bool bReadReturned = Read.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    EXPECT_TRUE(bReadReturned) << "GetLibrary blocked on the file write";
    // A rebind (account switch, then possibly deleting that account's files) does wait for the
    // write, so no write lands in an account's folder after the switch away from it.
    std::atomic<bool> bRebound{false};
    std::thread Rebinder([&] {
        Cache.Rebind(File.parent_path() / "metadata_other.json");
        bRebound = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    EXPECT_FALSE(bRebound.load()) << "the rebind must wait for the write in progress";

    Release.set_value();
    Writer.join();
    Rebinder.join();
    if (bReadReturned) {
        EXPECT_EQ(Read.get(), 0u) << "the new snapshot is visible only after its write";
    }
    EXPECT_TRUE(bRebound.load());
    EXPECT_TRUE(Cache.GetLibrary()->Playlists.empty()) << "the rebind came after the publish";
}

TEST(LibraryCache, SchemaRejectsCorruptOrMalformedFiles) {
    const auto File = FreshFile();
    {
        std::ofstream(File) << R"({"schema_version":1,"fetched_at":1,"playlists":[{"playlist_id":"LM","title":"x","track_count":1,
            "tracks":[{"video_id":"BAD ID","title":"t","artists":[],"album":{"id":"","name":""},"duration_seconds":0,"explicit":false}]}]})";
    }
    LibraryCacheManager Cache(File);
    const auto Loaded = Cache.LoadFromDisk();
    ASSERT_FALSE(Loaded);
    EXPECT_EQ(Loaded.error().Code, ErrorCode::SchemaViolation);
    EXPECT_TRUE(Cache.GetLibrary()->Playlists.empty()) << "a bad cache is ignored, not half-loaded";

    std::ofstream(File, std::ios::trunc) << "{ not json";
    EXPECT_FALSE(Cache.LoadFromDisk());

    LibrarySnapshot Bad;
    Playlist P;
    P.Id = "";
    Bad.Playlists.push_back(P);
    EXPECT_FALSE(Cache.Publish(Bad)) << "never persist something unreadable";
}

// ADR-0236: the schema leaves some fields untyped; json::value() threw on a wrong type, uncaught.
TEST(LibraryCache, WrongTypedFieldsTheSchemaAllowsReadAsMissing) {
    const auto File = FreshFile();
    {
        std::ofstream(File) << R"({"schema_version":1,"fetched_at":4102444800,"playlists":[{"playlist_id":"PLx","title":"Mix","track_count":2,
            "description":7,"author":["a"],"privacy":{"p":1},"thumbnail_url":false,"tracks":[]}]})";
    }
    LibraryCacheManager Cache(File);
    Result<void> Loaded;
    ASSERT_NO_THROW(Loaded = Cache.LoadFromDisk());
    ASSERT_TRUE(Loaded) << Loaded.error().ToString();
    const auto Library = Cache.GetLibrary();
    ASSERT_EQ(Library->Playlists.size(), 1u);
    const Playlist& List = Library->Playlists[0];
    EXPECT_EQ(List.Title, "Mix");
    EXPECT_EQ(List.TrackCount, 2);
    EXPECT_TRUE(List.Description.empty());
    EXPECT_TRUE(List.Author.empty());
    EXPECT_TRUE(List.Privacy.empty());
    EXPECT_TRUE(List.ThumbnailUrl.empty());
    EXPECT_EQ(Library->FetchedAtUnix, 4'102'444'800LL) << "a time past 2038 is kept";

    // The same document through FromJson directly, and one the schema would reject never throws either.
    nlohmann::json Json = nlohmann::json::parse(R"({"schema_version":1,"fetched_at":0,"playlists":[{"playlist_id":"PLy","title":"t","track_count":0,
        "owned":"yes","tracks":[]}]})");
    EXPECT_NO_THROW((void)LibrarySnapshot::FromJson(Json));
    Json["playlists"] = "not an array";
    Result<LibrarySnapshot> Rejected;
    EXPECT_NO_THROW(Rejected = LibrarySnapshot::FromJson(Json));
    EXPECT_FALSE(Rejected);
}
