#include <gtest/gtest.h>

#include <atomic>
#include <map>
#include <thread>

#include <nlohmann/json.hpp>

#include "engine/Public/Library/LibraryCache.h"
#include "engine/Public/Library/LibraryEdits.h"
#include "engine/Public/Library/LibrarySyncScheduler.h"
#include "tests/common/TestTempDir.h"

// Automatic library sync (ADR-0170..0172): local edits after mutations, targeted refreshes,
// and every trigger of the scheduler, against a fake library source and a stepped clock.

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    std::string Vid(const std::string& Prefix, const int N) {
        std::string V = Prefix + std::to_string(N);
        V.resize(11, '_');
        return V;
    }

    Track MakeTrack(const std::string& Id, const std::string& SetId = {}) {
        Track T;
        T.VideoId = Id;
        T.Title = "Song " + Id;
        T.Artists.push_back({"UCx", "Artist"});
        T.SetVideoId = SetId;
        return T;
    }

    /** The server: playlists with tracks, albums, subscriptions; counts every request by kind. */
    struct FakeServer final : ILibrarySource {
        std::map<std::string, Playlist> Lists;
        std::vector<Card> Albums;
        std::vector<Card> Subscriptions;
        /** Tracks per first batch (GetPlaylistHead). */
        std::size_t HeadSize = 100;
        std::map<std::string, int> Heads;
        std::map<std::string, int> Fulls;
        int ListCalls = 0;
        int AlbumCalls = 0;
        int SubscriptionCalls = 0;
        /** Runs at every request (tests inject a trigger mid-sync here). */
        std::function<void()> OnRequest;
        /** Requests in flight right now, and the most ever seen at once. */
        std::atomic<int> InFlight{0};
        std::atomic<int> MaxInFlight{0};

        struct Guard {
            FakeServer& S;
            explicit Guard(FakeServer& In) : S(In) {
                const int Now = ++S.InFlight;
                int Seen = S.MaxInFlight.load();
                while (Now > Seen && !S.MaxInFlight.compare_exchange_weak(Seen, Now)) {}
                if (S.OnRequest) { S.OnRequest(); }
            }
            ~Guard() { --S.InFlight; }
        };

        int Requests() const {
            int N = ListCalls + AlbumCalls + SubscriptionCalls;
            for (const auto& [Id, C] : Heads) { N += C; }
            for (const auto& [Id, C] : Fulls) { N += C; }
            return N;
        }
        void ResetCounts() {
            Heads.clear();
            Fulls.clear();
            ListCalls = AlbumCalls = SubscriptionCalls = 0;
        }
        Playlist& Put(const std::string& Id, const std::string& Title, const int Count, const bool bOwned = true) {
            Playlist P;
            P.Id = Id;
            P.Title = Title;
            P.bOwned = bOwned && Id != "LM";
            for (int I = 0; I < Count; ++I) {
                P.Tracks.push_back(MakeTrack(Vid(Id.substr(0, 4), I), "set-" + Id + std::to_string(I)));
            }
            P.TrackCount = Count;
            Lists[Id] = P;
            return Lists[Id];
        }

        Result<std::vector<Card>> GetLibraryPlaylists(const std::stop_token&) override {
            Guard G(*this);
            ++ListCalls;
            std::vector<Card> Out;
            for (const auto& [Id, P] : Lists) {
                if (Id == "LM") { continue; }
                Out.push_back(Card{.Kind = ItemKind::Playlist, .Title = P.Title, .Subtitle = "Playlist • " + std::to_string(P.TrackCount) + " songs", .BrowseId = "VL" + Id});
            }
            return Out;
        }
        Result<Playlist> GetPlaylist(const std::string& Id, const std::stop_token&) override {
            Guard G(*this);
            ++Fulls[Id];
            const auto It = Lists.find(Id);
            if (It == Lists.end()) { return MakeError(ErrorCode::NotFound, "no such playlist"); }
            return It->second;
        }
        Result<Playlist> GetPlaylistHead(const std::string& Id, const std::stop_token&) override {
            Guard G(*this);
            ++Heads[Id];
            const auto It = Lists.find(Id);
            if (It == Lists.end()) { return MakeError(ErrorCode::NotFound, "no such playlist"); }
            Playlist Head = It->second;
            if (Head.Tracks.size() > HeadSize) {
                Head.Tracks.resize(HeadSize);
                Head.ContinuationToken = "more";
            }
            return Head;
        }
        Result<std::vector<Card>> GetLibraryAlbums(const std::stop_token&) override {
            Guard G(*this);
            ++AlbumCalls;
            return Albums;
        }
        Result<std::vector<Card>> GetLibraryArtists(const std::stop_token&) override { return std::vector<Card>{}; }
        Result<std::vector<Card>> GetLibrarySubscriptions(const std::stop_token&) override {
            Guard G(*this);
            ++SubscriptionCalls;
            return Subscriptions;
        }
    };

    std::filesystem::path FreshFile() {
        const auto Dir = Testing::TestTempDir("ytm-autosync-tests");
        std::filesystem::create_directories(Dir);
        const auto Path = Dir / (std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()) + ".json");
        std::filesystem::remove(Path);
        return Path;
    }

    /** A library + sync over a fake server, synced once, with a scheduler on a stepped clock. */
    struct Rig {
        FakeServer Server;
        LibraryCacheManager Cache{FreshFile()};
        SyncService Sync{Server, Cache};
        LibrarySyncScheduler::Clock::time_point Clock = LibrarySyncScheduler::Clock::time_point{} + 1000h;
        bool bSession = true;
        std::vector<SyncTrigger> Finished;
        std::vector<LibraryTarget> Refreshed;
        LibrarySyncScheduler Scheduler{Sync,
                                       LibrarySyncScheduler::Hooks{
                                           .HasSession = [this] { return bSession; },
                                           .Now = [this] { return Clock; },
                                           .OnProgress = {},
                                           .OnFinished = [this](SyncTrigger T, const Result<int>&) { Finished.push_back(T); },
                                           .OnRefreshed = [this](const LibraryTarget& T, const Result<RefreshOutcome>&) { Refreshed.push_back(T); },
                                       }};

        int Pump() { return Scheduler.RunDue({}); }
        void Advance(std::chrono::milliseconds By) { Clock += By; }
        std::shared_ptr<const LibrarySnapshot> Library() const { return Cache.GetLibrary(); }
    };

    LibraryEdits::TrackLookup LookupIn(const LibrarySnapshot& S) {
        return [&S](const std::string& Id) { return LibraryEdits::FindTrack(S, Id); };
    }
} // namespace

// --- Local edits: the library is consistent right after each mutation ---

TEST(LibraryEdits, PlaylistEditsKeepTracksAndCountsConsistent) {
    LibrarySnapshot S;
    S.Playlists = {Playlist{.Id = "LM", .Title = "Liked", .TrackCount = 1, .Tracks = {MakeTrack("liked000001")}},
                   Playlist{.Id = "PLmine", .Title = "Mine", .TrackCount = 3, .bOwned = true,
                            .Tracks = {MakeTrack("aaaaaaaaaaa", "s1"), MakeTrack("bbbbbbbbbbb", "s2"), MakeTrack("ccccccccccc", "s3")}}};
    const LibrarySnapshot Known = S;

    // Add a track whose metadata is known (it's in liked songs): appended, counted, no entry id yet.
    ASSERT_TRUE(LibraryEdits::ApplyPlaylistEdits(S, "VLPLmine", {PlaylistEdit{.Action = PlaylistEdit::Kind::AddVideo, .VideoId = "liked000001"}}, LookupIn(Known)));
    const Playlist* P = S.FindPlaylist("PLmine");
    ASSERT_EQ(P->Tracks.size(), 4u);
    EXPECT_EQ(P->TrackCount, 4);
    EXPECT_EQ(P->Tracks.back().VideoId, "liked000001");
    EXPECT_TRUE(P->Tracks.back().SetVideoId.empty());

    // An unknown track is never invented: count and rows stay until the refresh lists it.
    EXPECT_FALSE(LibraryEdits::ApplyPlaylistEdits(S, "PLmine", {PlaylistEdit{.Action = PlaylistEdit::Kind::AddVideo, .VideoId = "unknown0001"}}, LookupIn(Known)));
    EXPECT_EQ(S.FindPlaylist("PLmine")->TrackCount, 4);

    // Remove by entry id, move before another entry, rename, privacy.
    ASSERT_TRUE(LibraryEdits::ApplyPlaylistEdits(S, "PLmine", {PlaylistEdit{.Action = PlaylistEdit::Kind::RemoveVideo, .VideoId = "bbbbbbbbbbb", .SetVideoId = "s2"}}, {}));
    ASSERT_TRUE(LibraryEdits::ApplyPlaylistEdits(S, "PLmine", {PlaylistEdit{.Action = PlaylistEdit::Kind::MoveBefore, .SetVideoId = "s3", .BeforeSetVideoId = "s1"}}, {}));
    ASSERT_TRUE(LibraryEdits::ApplyPlaylistEdits(S, "PLmine", {PlaylistEdit{.Action = PlaylistEdit::Kind::Rename, .Value = "Renamed"},
                                                               PlaylistEdit{.Action = PlaylistEdit::Kind::SetPrivacy, .Value = "PUBLIC"}}, {}));
    P = S.FindPlaylist("PLmine");
    ASSERT_EQ(P->Tracks.size(), 3u);
    EXPECT_EQ(P->TrackCount, 3);
    EXPECT_EQ(P->Tracks[0].SetVideoId, "s3");
    EXPECT_EQ(P->Tracks[1].SetVideoId, "s1");
    EXPECT_EQ(P->Title, "Renamed");
    EXPECT_EQ(P->Privacy, "PUBLIC");
    EXPECT_TRUE(LibrarySnapshot::FromJson(S.ToJson())) << "still a valid metadata.json";

    // A refused edit is put back exactly (restore from the snapshot before it).
    ASSERT_TRUE(LibraryEdits::Restore(S, Known, LibraryTarget{LibrarySection::Playlist, "PLmine"}));
    EXPECT_EQ(S.FindPlaylist("PLmine")->Tracks.size(), 3u);
    EXPECT_EQ(S.FindPlaylist("PLmine")->Title, "Mine");
    EXPECT_EQ(S.FindPlaylist("PLmine")->Tracks[1].SetVideoId, "s2");
}

TEST(LibraryEdits, CreateDeleteLikeAlbumAndSubscriptionEdits) {
    LibrarySnapshot S;
    S.Playlists = {Playlist{.Id = "LM", .Title = "Liked", .TrackCount = 1, .Tracks = {MakeTrack("liked000001")}},
                   Playlist{.Id = "PLold", .Title = "Old", .TrackCount = 1, .bOwned = true, .Tracks = {MakeTrack("ooooooooooo", "s")}},
                   Playlist{.Id = "PLsaved", .Title = "Someone's", .TrackCount = 1, .Tracks = {MakeTrack("ppppppppppp", "t")}}};
    S.Albums = {Card{.Kind = ItemKind::Album, .Title = "Discovery", .BrowseId = "MPREb_disc", .PlaylistId = "OLAK5uy_disc"}};
    S.Subscriptions = {Card{.Kind = ItemKind::Artist, .Title = "Daft Punk", .BrowseId = "UCdaft"}};
    const LibrarySnapshot Before = S;

    // Create: right after liked songs, owned, with the tracks we know.
    ASSERT_TRUE(LibraryEdits::AddCreatedPlaylist(S, "PLnew", "New", "", "PRIVATE", {"ooooooooooo", "unknown0001"}, LookupIn(Before)));
    ASSERT_EQ(S.Playlists[1].Id, "PLnew");
    EXPECT_TRUE(S.Playlists[1].bOwned);
    EXPECT_EQ(S.Playlists[1].TrackCount, 1) << "only what is known locally; the refresh brings the rest";

    // Delete, and a refused delete restored at its place.
    ASSERT_TRUE(LibraryEdits::RemovePlaylist(S, "VLPLold"));
    EXPECT_EQ(S.FindPlaylist("PLold"), nullptr);
    EXPECT_FALSE(LibraryEdits::RemovePlaylist(S, "LM")) << "liked songs are never deleted";
    ASSERT_TRUE(LibraryEdits::Restore(S, Before, LibraryTarget{LibrarySection::PlaylistList, {}}));
    ASSERT_NE(S.FindPlaylist("PLold"), nullptr);

    // Like a known track: top of liked songs, every copy carries the rating. Unlike: out again.
    ASSERT_TRUE(LibraryEdits::ApplyTrackRating(S, "ooooooooooo", LikeStatus::Like, LookupIn(Before)));
    EXPECT_EQ(S.FindPlaylist("LM")->Tracks.front().VideoId, "ooooooooooo");
    EXPECT_EQ(S.FindPlaylist("LM")->TrackCount, 2);
    EXPECT_EQ(S.FindPlaylist("PLold")->Tracks.front().Like, LikeStatus::Like);
    ASSERT_TRUE(LibraryEdits::ApplyTrackRating(S, "liked000001", LikeStatus::Indifferent, {}));
    EXPECT_EQ(S.FindPlaylist("LM")->Tracks.size(), 1u);
    EXPECT_EQ(S.FindPlaylist("LM")->TrackCount, 1);

    // Album removal by audio playlist id; saving waits for the refresh (no card known).
    EXPECT_FALSE(LibraryEdits::ApplyPlaylistRating(S, "OLAK5uy_disc", LikeStatus::Like, {}));
    ASSERT_TRUE(LibraryEdits::ApplyPlaylistRating(S, "OLAK5uy_disc", LikeStatus::Indifferent, "MPREb_disc"));
    EXPECT_TRUE(S.Albums.empty());
    // Un-saving someone else's playlist takes it out; an owned one is not un-liked away.
    ASSERT_TRUE(LibraryEdits::ApplyPlaylistRating(S, "VLPLsaved", LikeStatus::Indifferent, {}));
    EXPECT_EQ(S.FindPlaylist("PLsaved"), nullptr);
    EXPECT_FALSE(LibraryEdits::ApplyPlaylistRating(S, "PLold", LikeStatus::Indifferent, {}));

    // Unsubscribe removes the artist; subscribe waits for the refresh.
    EXPECT_FALSE(LibraryEdits::ApplySubscription(S, "UCdaft", true));
    ASSERT_TRUE(LibraryEdits::ApplySubscription(S, "UCdaft", false));
    EXPECT_TRUE(S.Subscriptions.empty());
    EXPECT_TRUE(LibrarySnapshot::FromJson(S.ToJson()));
}

// --- Targeted refreshes: the local copy follows the server ---

TEST(LibraryRefresh, APlaylistFollowsTheServerAndAnUnchangedOneCostsOneRequest) {
    Rig R;
    R.Server.Put("LM", "Liked", 3);
    R.Server.Put("PLmix", "Mix", 250);
    ASSERT_TRUE(R.Sync.RunOnce({}));
    R.Server.ResetCounts();

    // Unchanged (same count, same first batch, entry ids known): one request, nothing published.
    auto Same = R.Sync.RefreshTarget({LibrarySection::Playlist, "PLmix"}, {});
    ASSERT_TRUE(Same) << Same.error().ToString();
    EXPECT_FALSE(Same->bChanged);
    EXPECT_EQ(Same->Requests, 1);
    EXPECT_EQ(R.Server.Fulls["PLmix"], 0);

    // The server disagrees with an optimistic edit (it dropped the add, removed another track).
    ASSERT_TRUE(R.Cache.Update([](LibrarySnapshot& S) {
        Playlist* P = const_cast<Playlist*>(S.FindPlaylist("PLmix"));
        P->Tracks.push_back(MakeTrack("optimistic1"));
        ++P->TrackCount;
        return true;
    }));
    R.Server.Lists["PLmix"].Tracks.erase(R.Server.Lists["PLmix"].Tracks.begin() + 200);
    R.Server.Lists["PLmix"].TrackCount = 249;
    auto Fixed = R.Sync.RefreshTarget({LibrarySection::Playlist, "PLmix"}, {});
    ASSERT_TRUE(Fixed);
    EXPECT_TRUE(Fixed->bChanged);
    const Playlist* P = R.Library()->FindPlaylist("PLmix");
    EXPECT_EQ(P->TrackCount, 249);
    EXPECT_EQ(P->Tracks.size(), 249u);
    EXPECT_NE(P->Tracks.back().VideoId, "optimistic1");

    // Deleted elsewhere: the local copy goes.
    R.Server.Lists.erase("PLmix");
    ASSERT_TRUE(R.Sync.RefreshTarget({LibrarySection::Playlist, "PLmix"}, {}));
    EXPECT_EQ(R.Library()->FindPlaylist("PLmix"), nullptr);

    // Someone else's playlist that isn't in the library is never added by a refresh; an owned one is.
    R.Server.Put("PLtheirs", "Theirs", 3, /*bOwned*/ false);
    auto Theirs = R.Sync.RefreshTarget({LibrarySection::Playlist, "PLtheirs"}, {});
    ASSERT_TRUE(Theirs);
    EXPECT_FALSE(Theirs->bChanged);
    EXPECT_EQ(R.Library()->FindPlaylist("PLtheirs"), nullptr);
    R.Server.Put("PLmine2", "Mine", 2);
    ASSERT_TRUE(R.Sync.RefreshTarget({LibrarySection::Playlist, "PLmine2"}, {}));
    ASSERT_NE(R.Library()->FindPlaylist("PLmine2"), nullptr);
    EXPECT_EQ(R.Library()->Playlists[1].Id, "PLmine2") << "a new playlist goes right after liked songs";
}

TEST(LibraryRefresh, LikedSongsSpliceTheNewestBatchInOneRequest) {
    Rig R;
    R.Server.Put("LM", "Liked", 450);
    ASSERT_TRUE(R.Sync.RunOnce({}));
    R.Server.ResetCounts();

    // Two likes made on the phone land on top.
    auto& Server = R.Server.Lists["LM"].Tracks;
    Server.insert(Server.begin(), {MakeTrack("phonelike01"), MakeTrack("phonelike02")});
    R.Server.Lists["LM"].TrackCount = 452;
    auto Outcome = R.Sync.RefreshTarget({LibrarySection::Liked, {}}, {});
    ASSERT_TRUE(Outcome);
    EXPECT_EQ(Outcome->Requests, 1) << "the newest batch plus the old copy account for every track";
    EXPECT_EQ(R.Server.Fulls["LM"], 0);
    const Playlist* Liked = R.Library()->FindPlaylist("LM");
    ASSERT_EQ(Liked->Tracks.size(), 452u);
    EXPECT_EQ(Liked->Tracks[0].VideoId, "phonelike01");
    EXPECT_EQ(Liked->Tracks[451].VideoId, R.Server.Lists["LM"].Tracks[451].VideoId);

    // An unlike deep in the list doesn't add up: the whole list is fetched once.
    Server.erase(Server.begin() + 300);
    R.Server.Lists["LM"].TrackCount = 451;
    R.Server.ResetCounts();
    ASSERT_TRUE(R.Sync.RefreshTarget({LibrarySection::Liked, {}}, {}));
    EXPECT_EQ(R.Server.Fulls["LM"], 1);
    EXPECT_EQ(R.Library()->FindPlaylist("LM")->Tracks.size(), 451u);

    // A full sync uses the same check: an unchanged liked list costs one request, not five.
    R.Server.ResetCounts();
    ASSERT_TRUE(R.Sync.RunOnce({}));
    EXPECT_EQ(R.Server.Heads["LM"], 1);
    EXPECT_EQ(R.Server.Fulls["LM"], 0);
}

TEST(LibraryRefresh, ThePlaylistListAddsAndDropsPlaylistsAndQueuesTheirTracks) {
    Rig R;
    R.Server.Put("LM", "Liked", 1);
    R.Server.Put("PLkeep", "Keep", 2);
    R.Server.Put("PLgone", "Gone", 2);
    ASSERT_TRUE(R.Sync.RunOnce({}));

    R.Server.Lists.erase("PLgone");      // deleted on the web
    R.Server.Put("PLfresh", "Fresh", 4); // created on the phone
    R.Server.Put("PLkeep", "Keep", 3);   // grew
    auto Outcome = R.Sync.RefreshTarget({LibrarySection::PlaylistList, {}}, {});
    ASSERT_TRUE(Outcome);
    EXPECT_EQ(Outcome->Requests, 1);
    EXPECT_EQ(R.Library()->FindPlaylist("PLgone"), nullptr);
    ASSERT_NE(R.Library()->FindPlaylist("PLfresh"), nullptr);
    EXPECT_EQ(R.Library()->Playlists.front().Id, "LM");
    const std::vector<LibraryTarget> Expected = {{LibrarySection::Playlist, "PLfresh"}, {LibrarySection::Playlist, "PLkeep"}};
    EXPECT_EQ(Outcome->FollowUps, Expected) << "the new and the recounted playlist get their tracks next";
}

// --- Scheduler triggers ---

TEST(LibraryScheduler, FirstStartWithASessionAndNoCacheSyncsAtOnce) {
    Rig R;
    R.Server.Put("LM", "Liked", 2);
    R.Scheduler.OnEngineStarted(/*bHasCache*/ false, 0s);
    EXPECT_EQ(R.Scheduler.GetPendingFullSync(), SyncTrigger::FirstStart);
    EXPECT_EQ(R.Pump(), 1);
    EXPECT_EQ(R.Finished, std::vector{SyncTrigger::FirstStart});
    EXPECT_EQ(R.Library()->FindPlaylist("LM")->Tracks.size(), 2u);

    Rig SignedOut;
    SignedOut.bSession = false;
    SignedOut.Scheduler.OnEngineStarted(false, 0s);
    EXPECT_FALSE(SignedOut.Scheduler.GetPendingFullSync().has_value()) << "nothing to sync signed out";
    EXPECT_EQ(SignedOut.Server.Requests(), 0);
}

TEST(LibraryScheduler, StartupSyncsOnlyAStaleCacheAndManualIntervalTurnsItOff) {
    Rig Stale;
    Stale.Server.Put("LM", "Liked", 1);
    Stale.Scheduler.OnEngineStarted(true, 2h);
    EXPECT_EQ(Stale.Scheduler.GetPendingFullSync(), SyncTrigger::Startup);

    Rig Fresh;
    Fresh.Scheduler.OnEngineStarted(true, 10min);
    EXPECT_FALSE(Fresh.Scheduler.GetPendingFullSync().has_value());
    Fresh.Advance(49min);
    EXPECT_EQ(Fresh.Pump(), 0);
    Fresh.Advance(2min); // the cache is now an hour old: periodic
    Fresh.Server.Put("LM", "Liked", 1);
    EXPECT_EQ(Fresh.Pump(), 1);
    EXPECT_EQ(Fresh.Finished, std::vector{SyncTrigger::Periodic});

    Rig Manual;
    Manual.Scheduler.SetPeriodicInterval(0min);
    Manual.Scheduler.OnEngineStarted(true, 48h);
    EXPECT_FALSE(Manual.Scheduler.GetPendingFullSync().has_value());
    Manual.Scheduler.OnEngineStarted(false, 0s);
    EXPECT_EQ(Manual.Scheduler.GetPendingFullSync(), SyncTrigger::FirstStart) << "a missing library always syncs";
}

TEST(LibraryScheduler, SignInDuringARunningSyncQueuesAnotherAndManualJoinsTheRunningOne) {
    Rig R;
    R.Server.Put("LM", "Liked", 1);
    int ManualDone = 0;
    bool bInjected = false;
    R.Server.OnRequest = [&] {
        if (bInjected) { return; }
        bInjected = true;
        EXPECT_TRUE(R.Scheduler.IsSyncing());
        EXPECT_EQ(R.Scheduler.GetRunningTrigger(), SyncTrigger::Periodic);
        R.Scheduler.RequestFullSync(SyncTrigger::Manual, [&](Result<int>) { ++ManualDone; }); // F5 now: served by this one
        EXPECT_FALSE(R.Scheduler.GetPendingFullSync().has_value());
        R.Scheduler.RequestFullSync(SyncTrigger::SignIn); // a new session: this run belongs to the old one
        EXPECT_EQ(R.Scheduler.GetPendingFullSync(), SyncTrigger::SignIn);
    };
    R.Scheduler.RequestFullSync(SyncTrigger::Periodic);
    EXPECT_EQ(R.Pump(), 2);
    EXPECT_EQ(R.Finished, (std::vector{SyncTrigger::Periodic, SyncTrigger::SignIn}));
    EXPECT_EQ(ManualDone, 1);
}

TEST(LibraryScheduler, RequestsCoalesceIntoOneSync) {
    Rig R;
    R.Server.Put("LM", "Liked", 1);
    int Dones = 0;
    R.Scheduler.RequestFullSync(SyncTrigger::Periodic);
    R.Scheduler.RequestFullSync(SyncTrigger::Manual, [&](Result<int> Out) { Dones += Out ? 1 : 0; });
    R.Scheduler.RequestFullSync(SyncTrigger::Manual, [&](Result<int> Out) { Dones += Out ? 1 : 0; });
    EXPECT_EQ(R.Scheduler.GetPendingFullSync(), SyncTrigger::Manual) << "a user-facing request upgrades the waiting one";
    EXPECT_EQ(R.Pump(), 1);
    EXPECT_EQ(Dones, 2);
    EXPECT_EQ(R.Server.Heads["LM"], 1);
}

TEST(LibraryScheduler, AccountSwitchDropsTheOldIdentitysRefreshesAndSyncsTheNewOne) {
    Rig R;
    R.Server.Put("LM", "Liked", 1);
    R.Server.Put("PLa", "A", 1);
    ASSERT_TRUE(R.Sync.RunOnce({}));
    R.Server.ResetCounts();
    R.Scheduler.NoteLocalChange({{LibrarySection::Playlist, "PLa"}});
    // What the engine does on a switch: drop the old refreshes, rebind, request a sync.
    R.Scheduler.DropPendingRefreshes();
    R.Cache.Rebind(FreshFile().replace_extension(".other.json"));
    R.Scheduler.RequestFullSync(SyncTrigger::AccountSwitch);
    R.Advance(1min);
    EXPECT_EQ(R.Pump(), 1);
    EXPECT_EQ(R.Finished, std::vector{SyncTrigger::AccountSwitch});
    EXPECT_TRUE(R.Refreshed.empty());
    EXPECT_NE(R.Library()->FindPlaylist("PLa"), nullptr) << "the new identity got its own library";
}

TEST(LibraryScheduler, AMutationRefreshesOnlyItsTargetOnceAfterTheBurstSettles) {
    Rig R;
    R.Server.Put("LM", "Liked", 1);
    R.Server.Put("PLa", "A", 5);
    R.Server.Put("PLb", "B", 5);
    ASSERT_TRUE(R.Sync.RunOnce({}));
    R.Server.ResetCounts();

    // Five quick removes on the same playlist (each 1 s apart): one refresh, 3 s after the last.
    for (int I = 0; I < 5; ++I) {
        R.Scheduler.NoteLocalChange({{LibrarySection::Playlist, "PLa"}});
        R.Advance(1s);
        EXPECT_EQ(R.Pump(), 0) << "still inside the debounce";
    }
    EXPECT_EQ(R.Scheduler.GetPendingRefreshCount(), 1u);
    R.Advance(2s);
    EXPECT_EQ(R.Pump(), 1);
    EXPECT_EQ(R.Refreshed, (std::vector<LibraryTarget>{{LibrarySection::Playlist, "PLa"}}));
    EXPECT_EQ(R.Server.Heads["PLa"], 1);
    EXPECT_EQ(R.Server.Heads["PLb"], 0) << "targeted: other playlists are not touched";
    EXPECT_EQ(R.Server.Heads["LM"], 0) << "not a full sync";
    EXPECT_EQ(R.Server.ListCalls, 0);
}

TEST(LibraryScheduler, ContinuousEditsStillRefreshWithinTheMaximumWait) {
    Rig R;
    R.Server.Put("LM", "Liked", 1);
    ASSERT_TRUE(R.Sync.RunOnce({}));
    int Ran = 0;
    for (int I = 0; I < 20; ++I) { // an edit every second for 20 s
        R.Scheduler.NoteLocalChange({{LibrarySection::Liked, {}}});
        R.Advance(1s);
        Ran += R.Pump();
    }
    EXPECT_EQ(Ran, 1) << "refreshed once at the 15 s cap, not 20 times and not never";
}

TEST(LibraryScheduler, AFullSyncAfterAnEditMakesItsRefreshUnnecessary) {
    Rig R;
    R.Server.Put("LM", "Liked", 1);
    R.Scheduler.NoteLocalChange({{LibrarySection::Albums, {}}});
    R.Advance(1s);
    R.Scheduler.RequestFullSync(SyncTrigger::Manual);
    EXPECT_EQ(R.Pump(), 1);
    EXPECT_EQ(R.Scheduler.GetPendingRefreshCount(), 0u);
    R.Advance(10s);
    EXPECT_EQ(R.Pump(), 0);
    EXPECT_EQ(R.Server.AlbumCalls, 1) << "only the full sync's albums request";
}

TEST(LibraryScheduler, FocusRegainedAfterMinutesAwaySyncsOnceDebounced) {
    Rig R;
    R.Server.Put("LM", "Liked", 1);
    R.Scheduler.RequestFullSync(SyncTrigger::Manual);
    ASSERT_EQ(R.Pump(), 1);

    // A quick alt-tab: nothing.
    R.Scheduler.SetAppActive(false);
    R.Advance(30s);
    R.Scheduler.SetAppActive(true);
    EXPECT_FALSE(R.Scheduler.GetPendingFullSync().has_value());

    // Ten minutes away: one sync, 2 s after coming back; activating again meanwhile adds nothing.
    R.Scheduler.SetAppActive(false);
    R.Advance(10min);
    R.Scheduler.SetAppActive(true);
    EXPECT_EQ(R.Scheduler.GetPendingFullSync(), SyncTrigger::FocusRegained);
    R.Scheduler.SetAppActive(false);
    R.Scheduler.SetAppActive(true);
    EXPECT_EQ(R.Pump(), 0) << "debounced";
    R.Advance(2s);
    EXPECT_EQ(R.Pump(), 1);
    EXPECT_EQ(R.Finished.back(), SyncTrigger::FocusRegained);

    // Away long enough but synced a minute ago: the gap rule holds it back.
    R.Scheduler.SetAppActive(false);
    R.Advance(6min);
    R.Scheduler.RequestFullSync(SyncTrigger::Manual);
    ASSERT_EQ(R.Pump(), 1);
    R.Advance(1min);
    R.Scheduler.SetAppActive(true);
    EXPECT_FALSE(R.Scheduler.GetPendingFullSync().has_value());

    // Manual interval: focus never syncs.
    R.Scheduler.SetPeriodicInterval(0min);
    R.Scheduler.SetAppActive(false);
    R.Advance(1h);
    R.Scheduler.SetAppActive(true);
    EXPECT_FALSE(R.Scheduler.GetPendingFullSync().has_value());
}

TEST(LibraryScheduler, PeriodicRunsAfterTheIntervalOnlyWithASession) {
    Rig R;
    R.Server.Put("LM", "Liked", 1);
    R.Scheduler.SetPeriodicInterval(15min);
    R.Advance(14min);
    EXPECT_EQ(R.Pump(), 0);
    R.Advance(1min);
    EXPECT_EQ(R.Pump(), 1);
    EXPECT_EQ(R.Finished, std::vector{SyncTrigger::Periodic});
    R.bSession = false;
    R.Advance(15min);
    EXPECT_EQ(R.Pump(), 0) << "signed out: no request at all";
    EXPECT_EQ(R.Finished.size(), 1u);
}

TEST(LibraryScheduler, TheWorkerRunsEveryJobOneAtATime) {
    // Real thread, real clock, short delays: requests from many threads never overlap.
    FakeServer Server;
    Server.Put("LM", "Liked", 150);
    for (int I = 0; I < 6; ++I) {
        Server.Put("PL" + std::to_string(I), "P", 120);
    }
    LibraryCacheManager Cache(FreshFile());
    SyncService Sync(Server, Cache);
    std::atomic<int> Full{0};
    std::atomic<int> Refreshes{0};
    LibrarySyncScheduler Scheduler(
        Sync,
        LibrarySyncScheduler::Hooks{.HasSession = [] { return true; },
                                    .Now = {},
                                    .OnProgress = {},
                                    .OnFinished = [&](SyncTrigger, const Result<int>&) { ++Full; },
                                    .OnRefreshed = [&](const LibraryTarget&, const Result<RefreshOutcome>&) { ++Refreshes; }},
        LibrarySyncScheduler::Timing{.MutationDebounce = 20ms, .MutationMaxWait = 100ms, .FocusAway = 5min, .FocusDebounce = 20ms, .AutoMinGap = 5min});
    Scheduler.Start();
    std::vector<std::jthread> Callers;
    for (int T = 0; T < 4; ++T) {
        Callers.emplace_back([&Scheduler, T] {
            Scheduler.RequestFullSync(T == 0 ? SyncTrigger::SignIn : SyncTrigger::Manual);
            Scheduler.NoteLocalChange({{LibrarySection::Playlist, "PL" + std::to_string(T)}, {LibrarySection::Liked, {}}});
        });
    }
    Callers.clear();
    const auto Deadline = std::chrono::steady_clock::now() + 10s;
    while ((Full.load() < 1 || Scheduler.GetPendingRefreshCount() > 0 || Scheduler.IsSyncing() || Scheduler.GetPendingFullSync()) &&
           std::chrono::steady_clock::now() < Deadline) {
        std::this_thread::sleep_for(10ms);
    }
    std::this_thread::sleep_for(100ms);
    Scheduler.Stop();
    EXPECT_GE(Full.load(), 1);
    EXPECT_LE(Full.load(), 2) << "four requests coalesced";
    EXPECT_EQ(Server.MaxInFlight.load(), 1) << "never two requests at once";
    EXPECT_EQ(Cache.GetLibrary()->Playlists.size(), 7u);
}

// v24: Android's Data Saver on mobile data pauses what the app does on its own, nothing else.
TEST(LibraryAutoSync, DataSaverPausesOnlyTheAutomaticSyncs) {
    Rig R;
    R.Scheduler.SetPeriodicInterval(60min);
    R.Scheduler.SetAutomaticAllowed(false);
    R.Advance(61min);
    R.Pump();
    EXPECT_TRUE(R.Finished.empty()) << "the periodic sync waits";
    R.Scheduler.OnEngineStarted(true, 3h);
    R.Pump();
    EXPECT_TRUE(R.Finished.empty()) << "so does the one for a stale cache at startup";
    R.Scheduler.SetAppActive(false);
    R.Advance(10min);
    R.Scheduler.SetAppActive(true);
    R.Advance(5s);
    R.Pump();
    EXPECT_TRUE(R.Finished.empty()) << "and the one on focus";

    R.Scheduler.RequestFullSync(SyncTrigger::Manual);
    R.Pump();
    EXPECT_EQ(R.Finished, std::vector{SyncTrigger::Manual}) << "Sync now still works";

    R.Advance(61min);
    R.Pump();
    EXPECT_EQ(R.Finished.size(), 1u);
    R.Scheduler.SetAutomaticAllowed(true);
    R.Pump();
    EXPECT_EQ(R.Finished, (std::vector{SyncTrigger::Manual, SyncTrigger::Periodic})) << "the missed one runs now";
    R.Pump();
    EXPECT_EQ(R.Finished.size(), 2u) << "once";
}
