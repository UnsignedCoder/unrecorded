#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <thread>

#include <filesystem>
#include <fstream>

#include <nlohmann/json.hpp>

#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Lyrics/LrcParser.h"
#include "engine/Public/Lyrics/LyricsCache.h"
#include "engine/Public/Lyrics/LyricsOffsetStore.h"
#include "tests/common/SecretStorage.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    template <typename P>
    bool WaitUntil(P Predicate, std::chrono::milliseconds Limit) {
        const auto Deadline = std::chrono::steady_clock::now() + Limit;
        while (!Predicate() && std::chrono::steady_clock::now() < Deadline) {
            std::this_thread::sleep_for(20ms);
        }
        return Predicate();
    }

    EngineOptions Headless() {
        return EngineOptions{.bNullAudio = true, .bRunCanary = false, .bAllowFallback = false};
    }
} // namespace

// Tests run with YTM_DESKTOP_HOME pointing at a throwaway folder (see tests/CMakeLists.txt), signed out.
TEST(EngineApi, StartsSignedOutAndPublishesTheStartupEvents) {
    auto Created = Engine::Create(Headless());
    ASSERT_TRUE(Created) << Created.error().ToString();
    Engine& E = **Created;
    std::atomic<bool> bAccount{false}, bBackend{false}, bLibrary{false};
    auto S1 = E.Events().Subscribe<Events::AccountChanged>([&](const Events::AccountChanged& A) { bAccount = !A.bSignedIn; });
    auto S2 = E.Events().Subscribe<Events::BackendChanged>([&](const Events::BackendChanged&) { bBackend = true; });
    auto S3 = E.Events().Subscribe<Events::LibraryUpdated>([&](const Events::LibraryUpdated& L) { bLibrary = L.Library != nullptr; });
    // The startup task may already have run before we subscribed; the getters still tell.
    ASSERT_TRUE(WaitUntil([&] { return bBackend.load() || E.GetBackendDecision().Reason != "starting"; }, 10s));
    EXPECT_FALSE(E.IsSignedIn());
    EXPECT_FALSE(E.GetAccount().has_value());
    EXPECT_EQ(E.GetBackendDecision().Choice, BackendChoice::Native); // fallback disabled in this test
    EXPECT_NE(E.GetLibrary(), nullptr);
    EXPECT_TRUE(E.SearchLibrary("anything").empty());
    EXPECT_EQ(EngineApiVersion, 23);
    EXPECT_TRUE(E.GetIdentity().IsDefault());
    EXPECT_EQ(E.GetPlaybackPosition(), std::chrono::milliseconds{0}) << "nothing playing";
}

// v13 (ADR-0173): an offline (here: signed-out) start opens the default account where accounts.json
// last saw it, with files named by its account key. (Bad keys: AppBridgeTests, AccountDirectoryTests.)
TEST(EngineApi, WarmStartOpensTheDefaultAccountWhereItWasLastSeen) {
    ASSERT_TRUE(Paths::Initialise());
    const std::string OwnerKey = "00112233445566ff";
    const std::string DefaultKey = "aabbccddeeff0011";
    const std::filesystem::path File = Paths::GetDataDir() / "accounts.json";
    {
        std::ofstream Out(File, std::ios::binary | std::ios::trunc);
        Out << R"({"version":1,"legacy_owner":")" << OwnerKey << R"(","known":[{"auth_user":0,"page_id":"","key":")" << OwnerKey
            << R"("},{"auth_user":1,"page_id":"","key":")" << DefaultKey << R"("}]})";
    }
    {
        EngineOptions Options = Headless();
        Options.DefaultAccountKey = DefaultKey;
        auto Created = Engine::Create(Options);
        ASSERT_TRUE(Created) << Created.error().ToString();
        EXPECT_EQ((*Created)->GetIdentity(), *AccountIdentity::Make(1));
        EXPECT_EQ((*Created)->GetListeningDbPath().filename().string(), "listening-" + DefaultKey + ".db");
    }
    std::error_code Ec;
    std::filesystem::remove(File, Ec);
    for (const char* Name : {"listening-", "queue-", "metadata-"}) {
        for (const char* Ext : {".db", ".db-wal", ".db-shm", ".json"}) {
            std::filesystem::remove(Paths::GetDataDir() / (Name + DefaultKey + Ext), Ec);
        }
    }
}

// v8 (ADR-0170): signed out, no trigger syncs; a manual sync ends at once with NotSignedIn and
// a finished event (so a UI showing "syncing" stops), without a single request.
TEST(EngineApi, SignedOutTheAutomaticTriggersStayQuietAndManualSyncExplains) {
    auto Created = Engine::Create(Headless());
    ASSERT_TRUE(Created) << Created.error().ToString();
    Engine& E = **Created;
    std::atomic<int> Started{0}, Finished{0};
    std::atomic<SyncTrigger> LastTrigger{SyncTrigger::Periodic};
    auto Sub = E.Events().Subscribe<Events::LibrarySyncProgress>([&](const Events::LibrarySyncProgress& P) {
        (P.bFinished ? Finished : Started)++;
        LastTrigger = P.Trigger;
    });
    ASSERT_TRUE(WaitUntil([&] { return E.GetBackendDecision().Reason != "starting"; }, 10s)); // startup ran (no cache, no session)
    E.SetAppActive(false);
    E.SetAppActive(true);
    E.SetLibrarySyncInterval(15);
    std::this_thread::sleep_for(200ms);
    EXPECT_EQ(Started.load() + Finished.load(), 0) << "no first-start, focus or periodic sync signed out";
    EXPECT_FALSE(E.IsLibrarySyncing());

    std::promise<Result<int>> Outcome;
    E.SyncLibrary([&](Result<int> R) { Outcome.set_value(std::move(R)); });
    auto Future = Outcome.get_future();
    ASSERT_EQ(Future.wait_for(10s), std::future_status::ready);
    const Result<int> R = Future.get();
    ASSERT_FALSE(R);
    EXPECT_EQ(R.error().Code, ErrorCode::NotSignedIn);
    EXPECT_TRUE(WaitUntil([&] { return Finished.load() == 1; }, 5s));
    EXPECT_EQ(Started.load(), 0);
    EXPECT_EQ(LastTrigger.load(), SyncTrigger::Manual);
}

// v12 visualizer: with nothing playing the spectrum is silent and not live, whether or not the tap is on.
TEST(EngineApi, AudioSpectrumIsSilentAndNotLiveWithNothingPlaying) {
    auto Created = Engine::Create(Headless());
    ASSERT_TRUE(Created) << Created.error().ToString();
    Engine& E = **Created;
    AudioSpectrum S;
    EXPECT_FALSE(E.GetAudioSpectrum(S)) << "tap off";
    EXPECT_FALSE(S.bLive);
    EXPECT_FALSE(S.bPcmAvailable);
    E.SetAudioSpectrumEnabled(true);
    for (int Frame = 0; Frame < 5; ++Frame) {
        EXPECT_FALSE(E.GetAudioSpectrum(S)) << "tap on, nothing playing";
    }
    for (const float Band : S.Bands) {
        EXPECT_FLOAT_EQ(Band, 0.0f);
    }
    EXPECT_FLOAT_EQ(S.Rms, 0.0f);
    E.SetAudioSpectrumEnabled(false);
}

// ADR-0234: a caller that loses the busy flag gets the last published frame, never Analyzer
// mid-update. Two threads hammer it; every frame either caller sees must be a whole frame.
TEST(EngineApi, AudioSpectrumFromTwoThreadsAtOnceGivesWholeFrames) {
    auto Created = Engine::Create(Headless());
    ASSERT_TRUE(Created) << Created.error().ToString();
    Engine& E = **Created;
    E.SetAudioSpectrumEnabled(true);
    std::atomic<int> BadFrames = 0;
    auto Hammer = [&] {
        for (int Frame = 0; Frame < 2000; ++Frame) {
            AudioSpectrum S;
            (void)E.GetAudioSpectrum(S);
            for (const float Band : S.Bands) {
                if (!(Band >= 0.0f && Band <= 1.0f)) {
                    ++BadFrames;
                }
            }
            if (S.bLive) {
                ++BadFrames; // nothing is playing
            }
        }
    };
    {
        std::jthread A(Hammer);
        std::jthread B(Hammer);
    }
    EXPECT_EQ(BadFrames.load(), 0);
    E.SetAudioSpectrumEnabled(false);
}

TEST(EngineApi, SyncedLyricsComeFromTheCacheWithTheStoredNudge) {
    auto Created = Engine::Create(Headless());
    ASSERT_TRUE(Created) << Created.error().ToString();
    Engine& E = **Created;
    const std::string Id = "cachedlyr01";
    // Seed the same files the engine uses (its stores read them lazily, on first use).
    Lyrics::Document Seed = Lyrics::ParseLrc("[00:01.00]from the cache\n", 10'000);
    Seed.Origin = Lyrics::Source::Lrclib;
    Seed.Attribution = "LRCLIB";
    ASSERT_TRUE(Lyrics::LyricsCache(Paths::GetCacheDir() / "lyrics").Store(Id, Seed));
    ASSERT_TRUE(Lyrics::LyricsOffsetStore(Paths::GetDataDir() / "lyrics_offsets.json").Set(Id, 150));

    std::promise<Result<std::optional<Lyrics::Document>>> Got;
    E.GetSyncedLyrics(Id, [&](Result<std::optional<Lyrics::Document>> R) { Got.set_value(std::move(R)); });
    Result<std::optional<Lyrics::Document>> R = Got.get_future().get();
    ASSERT_TRUE(R && *R) << "a cache hit needs no network";
    EXPECT_EQ((*R)->Lines[0].Text, "from the cache");
    EXPECT_EQ((*R)->Attribution, "LRCLIB");
    EXPECT_EQ((*R)->OffsetMs, 150);

    std::promise<Result<std::optional<Lyrics::Document>>> Bad;
    E.GetSyncedLyrics("../../evil", [&](Result<std::optional<Lyrics::Document>> X) { Bad.set_value(std::move(X)); });
    Result<std::optional<Lyrics::Document>> B = Bad.get_future().get();
    ASSERT_FALSE(B);
    EXPECT_EQ(B.error().Code, ErrorCode::InvalidArgument);
}

#if defined(_WIN32) // Android has no engine-owned WebView profile (LoginActivity, 14.2; Posix/LoginWindow.cpp)
// M6: sign-out must not leave the Google session in the WebView2 profile on disk.
TEST(EngineApi, SignOutDeletesTheWebView2Profile) {
    auto Created = Engine::Create(Headless());
    ASSERT_TRUE(Created) << Created.error().ToString();
    const auto Profile = Paths::GetLocalDir() / "webview2-login";
    std::filesystem::create_directories(Profile / "EBWebView" / "Default");
    std::ofstream(Profile / "EBWebView" / "Default" / "Cookies") << "planted";

    std::promise<Result<void>> Outcome;
    (*Created)->SignOut([&](Result<void> R) { Outcome.set_value(std::move(R)); });
    auto Future = Outcome.get_future();
    ASSERT_EQ(Future.wait_for(60s), std::future_status::ready);
    const Result<void> R = Future.get();
    EXPECT_TRUE(R) << R.error().ToString();
    EXPECT_FALSE(std::filesystem::exists(Profile));
    EXPECT_FALSE((*Created)->IsSignedIn());
}
#endif

TEST(EngineApi, QueueSurvivesARestart) {
    const std::vector<Track> Tracks = {Track{.VideoId = "dQw4w9WgXcQ", .Title = "A"}, Track{.VideoId = "kJQP7kiw5Fk", .Title = "B"}};
    {
        auto E = Engine::Create(Headless());
        ASSERT_TRUE(E);
        (*E)->Queue().SetQueue(Tracks, 1, QueueContext{});
    }
    auto Again = Engine::Create(Headless());
    ASSERT_TRUE(Again);
    const auto Items = (*Again)->Queue().GetItems();
    ASSERT_EQ(Items.size(), 2u);
    EXPECT_EQ(Items[1].Song.VideoId, "kJQP7kiw5Fk");
    EXPECT_EQ((*Again)->Queue().GetCurrentIndex(), 1u);
    (*Again)->Queue().ClearUpcoming();
}

// v16: the last song comes back paused where it was, without loading or reporting anything.
TEST(EngineApi, TheLastSongIsCuedWhereItWasAfterARestart) {
    const std::vector<Track> Tracks = {Track{.VideoId = "dQw4w9WgXcQ", .Title = "A", .DurationSeconds = 212}, Track{.VideoId = "kJQP7kiw5Fk", .Title = "B", .DurationSeconds = 282}};
    {
        auto E = Engine::Create(Headless());
        ASSERT_TRUE(E);
        (*E)->Queue().SetQueue(Tracks, 1, QueueContext{});
    }
    // The resume point as a session that paused 1:30 into B would have written it.
    ASSERT_TRUE(Paths::Initialise());
    const auto File = Paths::GetDataDir() / "queue.json";
    nlohmann::json Saved;
    {
        std::ifstream In(File, std::ios::binary);
        Saved = nlohmann::json::parse(In);
    }
    Saved["resume"] = {{"video_id", "kJQP7kiw5Fk"}, {"position_ms", 90000}};
    std::ofstream(File, std::ios::binary | std::ios::trunc) << Saved.dump();

    auto Again = Engine::Create(Headless());
    ASSERT_TRUE(Again);
    (*Again)->Playback().WaitIdle();
    const PlaybackSnapshot S = (*Again)->Playback().GetSnapshot();
    ASSERT_TRUE(S.Current.has_value()) << "the player shows the last song";
    EXPECT_EQ(S.Current->Song.VideoId, "kJQP7kiw5Fk");
    EXPECT_EQ(S.State, PlayerState::Paused);
    EXPECT_EQ(S.Position, std::chrono::milliseconds{90000});
    EXPECT_EQ(S.Duration, std::chrono::milliseconds{282000});
    EXPECT_TRUE(S.Source.empty()) << "nothing was loaded";

    // Seeking a cued song moves the cue only; Stop drops it.
    (*Again)->Playback().Seek(std::chrono::milliseconds{120000});
    (*Again)->Playback().WaitIdle();
    EXPECT_EQ((*Again)->Playback().GetSnapshot().Position, std::chrono::milliseconds{120000});
    EXPECT_EQ((*Again)->Playback().GetSnapshot().State, PlayerState::Paused);
    // v18: another Connect device playing drops the cue (DropCue); nothing was loaded either way.
    (*Again)->Playback().DropCue();
    (*Again)->Playback().WaitIdle();
    EXPECT_EQ((*Again)->Playback().GetSnapshot().State, PlayerState::Idle);
    EXPECT_TRUE((*Again)->Playback().GetSnapshot().Source.empty());
    (*Again)->Playback().Stop();
    (*Again)->Playback().WaitIdle();
    EXPECT_EQ((*Again)->Playback().GetSnapshot().State, PlayerState::Idle);
    (*Again)->Queue().ClearUpcoming();
}

TEST(EngineApi, AHostileOrStaleResumePointStartsTheSongFromTheTop) {
    const std::vector<Track> Tracks = {Track{.VideoId = "dQw4w9WgXcQ", .Title = "A", .DurationSeconds = 212}};
    for (const nlohmann::json& Resume : {nlohmann::json{{"video_id", "../../x"}, {"position_ms", 5000}},
                                         nlohmann::json{{"video_id", "kJQP7kiw5Fk"}, {"position_ms", 5000}}, // another song
                                         nlohmann::json{{"video_id", "dQw4w9WgXcQ"}, {"position_ms", -4}},
                                         nlohmann::json{{"video_id", "dQw4w9WgXcQ"}, {"position_ms", 211000}}, // nearly ended
                                         nlohmann::json("oops")}) {
        {
            auto E = Engine::Create(Headless());
            ASSERT_TRUE(E);
            (*E)->Queue().SetQueue(Tracks, 0, QueueContext{});
        }
        const auto File = Paths::GetDataDir() / "queue.json";
        nlohmann::json Saved;
        {
            std::ifstream In(File, std::ios::binary);
            Saved = nlohmann::json::parse(In);
        }
        Saved["resume"] = Resume;
        std::ofstream(File, std::ios::binary | std::ios::trunc) << Saved.dump();
        auto Again = Engine::Create(Headless());
        ASSERT_TRUE(Again) << Resume.dump();
        (*Again)->Playback().WaitIdle();
        const PlaybackSnapshot S = (*Again)->Playback().GetSnapshot();
        ASSERT_TRUE(S.Current.has_value()) << Resume.dump();
        EXPECT_EQ(S.State, PlayerState::Paused) << Resume.dump();
        EXPECT_EQ(S.Position, std::chrono::milliseconds{0}) << Resume.dump();
        (*Again)->Queue().ClearUpcoming();
    }
}

// v19 (ADR-0211): the albums and artists of the last session are read at startup, per identity.
TEST(EngineApi, CachedAlbumsAndArtistsComeBackAfterARestartPerIdentity) {
    ASSERT_TRUE(Paths::Initialise());
    Album A;
    A.BrowseId = "MPREb_cached";
    A.Title = "On disk";
    A.Tracks = {Track{.VideoId = "dQw4w9WgXcQ", .Title = "One"}};
    Artist R;
    R.ChannelId = "UCcached";
    R.Name = "Someone";
    {
        DetailPageCache Writer; // what an earlier session's GetAlbum/GetArtist left behind
        Writer.Rebind(Paths::GetCacheDir() / "details.json");
        ASSERT_TRUE(Writer.PutAlbum(A, 1234, Writer.GetEpoch()));
        ASSERT_TRUE(Writer.PutArtist(R, 1235, Writer.GetEpoch()));
    }
    {
        auto E = Engine::Create(Headless());
        ASSERT_TRUE(E);
        const std::optional<CachedAlbum> Album = (*E)->GetCachedAlbum("MPREb_cached");
        ASSERT_TRUE(Album) << "the first open after a start has its copy";
        EXPECT_EQ(Album->Value.Title, "On disk");
        EXPECT_EQ(Album->SavedAtMs, 1234);
        ASSERT_TRUE((*E)->GetCachedArtist("UCcached"));
        EXPECT_FALSE((*E)->GetCachedAlbum("MPREb_never"));
    }
    EngineOptions AsBrand = Headless();
    AsBrand.AuthUser = 1;
    AsBrand.PageId = "100000000000000000002";
    auto Other = Engine::Create(AsBrand);
    ASSERT_TRUE(Other);
    EXPECT_FALSE((*Other)->GetCachedAlbum("MPREb_cached")) << "another identity never sees this one's pages";
}

TEST(EngineApi, TypeConfusedQueueFileIsQuarantinedNotFatal) {
    ASSERT_TRUE(Paths::Initialise());
    const auto File = Paths::GetDataDir() / "queue.json";
    const auto Quarantine = Paths::GetDataDir() / "queue.json.corrupt";
    std::filesystem::remove(Quarantine);
    std::ofstream(File, std::ios::binary | std::ios::trunc) << R"({"version":1,"items":"oops","current":"zero"})";
    {
        auto E = Engine::Create(Headless());
        ASSERT_TRUE(E) << "a hostile queue.json must not stop startup";
        EXPECT_TRUE((*E)->Queue().GetItems().empty());
        EXPECT_TRUE(std::filesystem::exists(Quarantine)) << "moved aside for inspection, like settings.json";
    }
    std::filesystem::remove(Quarantine);
}

// v7 (1.7.3): the stored identity picks its own queue, library and history files; the default
// identity keeps the legacy names. Signed out, nothing is verified and no request is made.
TEST(EngineApi, StoredIdentityUsesItsOwnQueueFile) {
    const std::vector<Track> Mine = {Track{.VideoId = "dQw4w9WgXcQ", .Title = "Main"}};
    const std::vector<Track> Theirs = {Track{.VideoId = "kJQP7kiw5Fk", .Title = "Brand"}};
    EngineOptions AsBrand = Headless();
    AsBrand.AuthUser = 1;
    AsBrand.PageId = "100000000000000000001";
    const std::string Suffix = AccountIdentity::Make(1, "100000000000000000001")->StorageSuffix();
    {
        auto E = Engine::Create(Headless());
        ASSERT_TRUE(E);
        (*E)->Queue().SetQueue(Mine, 0, QueueContext{});
    }
    {
        auto E = Engine::Create(AsBrand);
        ASSERT_TRUE(E);
        EXPECT_EQ((*E)->GetIdentity().AuthUser, 1);
        EXPECT_EQ((*E)->GetIdentity().PageId, "100000000000000000001");
        EXPECT_TRUE((*E)->Queue().GetItems().empty()) << "another identity starts with its own (empty) queue";
        (*E)->Queue().SetQueue(Theirs, 0, QueueContext{});
    }
    EXPECT_TRUE(std::filesystem::exists(Paths::GetDataDir() / ("queue" + Suffix + ".json")));
    EXPECT_TRUE(std::filesystem::exists(Paths::GetDataDir() / ("listening" + Suffix + ".db")));
    {
        auto E = Engine::Create(Headless());
        ASSERT_TRUE(E);
        const auto Items = (*E)->Queue().GetItems();
        ASSERT_EQ(Items.size(), 1u);
        EXPECT_EQ(Items[0].Song.VideoId, "dQw4w9WgXcQ") << "the main account's queue was not touched";
        (*E)->Queue().ClearUpcoming();
    }
    std::error_code Ec;
    std::filesystem::remove(Paths::GetDataDir() / ("queue" + Suffix + ".json"), Ec);
}

TEST(EngineApi, InvalidStoredIdentityFallsBackToTheDefault) {
    EngineOptions Bad = Headless();
    Bad.AuthUser = 42;
    Bad.PageId = "../../etc/passwd";
    auto E = Engine::Create(Bad);
    ASSERT_TRUE(E);
    EXPECT_TRUE((*E)->GetIdentity().IsDefault());
}

TEST(EngineApi, SwitchingNeedsASessionAndAValidIdentity) {
    auto Created = Engine::Create(Headless());
    ASSERT_TRUE(Created);
    std::promise<Result<AccountInfo>> SignedOut;
    (*Created)->SwitchIdentity(*AccountIdentity::Make(1), [&](Result<AccountInfo> R) { SignedOut.set_value(std::move(R)); });
    const auto R = SignedOut.get_future().get();
    ASSERT_FALSE(R);
    EXPECT_EQ(R.error().Code, ErrorCode::NotSignedIn);

    AccountIdentity Forged;
    Forged.AuthUser = 3;
    Forged.PageId = "not-a-page-id";
    std::promise<Result<AccountInfo>> Invalid;
    (*Created)->SwitchIdentity(Forged, [&](Result<AccountInfo> X) { Invalid.set_value(std::move(X)); });
    const auto I = Invalid.get_future().get();
    ASSERT_FALSE(I);
    EXPECT_EQ(I.error().Code, ErrorCode::InvalidArgument);

    std::promise<Result<std::vector<AccountListEntry>>> List;
    (*Created)->ListAccounts([&](Result<std::vector<AccountListEntry>> L) { List.set_value(std::move(L)); });
    const auto L = List.get_future().get();
    ASSERT_FALSE(L);
    EXPECT_EQ(L.error().Code, ErrorCode::NotSignedIn);
}

TEST(EngineApi, RemovingAnAccountNeedsASessionAndAValidKey) {
    auto Created = Engine::Create(Headless());
    ASSERT_TRUE(Created);
    std::promise<Result<void>> Bad;
    (*Created)->RemoveAccount("../accounts", [&](Result<void> R) { Bad.set_value(std::move(R)); });
    const auto B = Bad.get_future().get();
    ASSERT_FALSE(B);
    EXPECT_EQ(B.error().Code, ErrorCode::InvalidArgument);

    std::promise<Result<void>> SignedOut;
    (*Created)->RemoveAccount("0123456789abcdef", [&](Result<void> R) { SignedOut.set_value(std::move(R)); });
    const auto S = SignedOut.get_future().get();
    ASSERT_FALSE(S);
    EXPECT_EQ(S.error().Code, ErrorCode::NotSignedIn);

    std::promise<Result<void>> Restore;
    (*Created)->RestoreAccount("0123456789abcdef", [&](Result<void> R) { Restore.set_value(std::move(R)); });
    EXPECT_TRUE(Restore.get_future().get()) << "restoring something not removed is a no-op";
}

// Whole stack through the facade: browse home, then play a track (null audio) and see the
// playback + play-instance events.
TEST(EngineApi, LIVE_BrowsesAndPlaysThroughTheFacade) {
    auto Created = Engine::Create(EngineOptions{.bNullAudio = true, .bRunCanary = false, .bAllowFallback = false});
    ASSERT_TRUE(Created);
    Engine& E = **Created;

    std::promise<Result<ShelfPage>> Home;
    E.Browse("FEmusic_home", [&](Result<ShelfPage> R) { Home.set_value(std::move(R)); });
    auto HomeFuture = Home.get_future();
    ASSERT_EQ(HomeFuture.wait_for(30s), std::future_status::ready);
    const Result<ShelfPage> Page = HomeFuture.get();
    ASSERT_TRUE(Page) << Page.error().ToString();
    EXPECT_FALSE(Page->Shelves.empty());

    std::atomic<bool> bStarted{false};
    std::atomic<bool> bPlaying{false};
    auto S1 = E.Events().Subscribe<Events::PlaybackInstance>([&](const Events::PlaybackInstance& I) {
        if (I.Event.Type == PlaybackInstanceEvent::Kind::Started) { bStarted = true; }
    });
    auto S2 = E.Events().Subscribe<Events::PlaybackChanged>([&](const Events::PlaybackChanged& P) {
        if (P.Snapshot.State == PlayerState::Playing) { bPlaying = true; }
    });
    E.PlayTracks({Track{.VideoId = "dQw4w9WgXcQ", .Title = "Never Gonna Give You Up", .DurationSeconds = 213}}, 0, QueueContext{});
    ASSERT_TRUE(WaitUntil([&] { return bPlaying.load(); }, 30s)) << E.Playback().GetSnapshot().LastError;
    EXPECT_TRUE(bStarted);
    EXPECT_EQ(E.Playback().GetSnapshot().Source, "native");
    std::this_thread::sleep_for(1500ms);
    EXPECT_GT(E.Playback().GetSnapshot().Position.count(), 500);
    E.Playback().Stop();
    E.Queue().ClearUpcoming();
}

// v3 (7.12.3): the settings page's view of the audio cache and the download commands, signed out.
TEST(EngineApi, AudioCacheInfoAndDownloadsSignedOut) {
    YTM_SKIP_WITHOUT_SECRET_STORAGE(); // the cache key is sealed with SecretProtector
    auto Created = Engine::Create(Headless());
    ASSERT_TRUE(Created) << Created.error().ToString();
    Engine& E = **Created;
    const AudioCacheInfo Info = E.GetAudioCacheInfo();
    ASSERT_TRUE(Info.bAvailable);
    EXPECT_FALSE(Info.Directory.empty());
    EXPECT_FALSE(E.IsDownloaded("dQw4w9WgXcQ"));

    auto Call = [](auto&& Start) {
        std::promise<Result<void>> Outcome;
        Start([&Outcome](Result<void> R) { Outcome.set_value(std::move(R)); });
        auto Future = Outcome.get_future();
        EXPECT_EQ(Future.wait_for(30s), std::future_status::ready);
        return Future.get();
    };
    // Downloading an uncached track needs a session (a signed-out stream stops after a minute).
    const Result<void> Download = Call([&](Completion<void> Done) { E.SetDownloaded("dQw4w9WgXcQ", true, std::move(Done)); });
    ASSERT_FALSE(Download);
    EXPECT_EQ(Download.error().Code, ErrorCode::NotSignedIn);
    // Releasing something that isn't cached is a no-op, and clearing an empty cache succeeds.
    EXPECT_TRUE(Call([&](Completion<void> Done) { E.SetDownloaded("dQw4w9WgXcQ", false, std::move(Done)); }));
    EXPECT_TRUE(Call([&](Completion<void> Done) { E.ClearAudioCache(std::move(Done)); }));
    E.SetAudioCacheLimit(512ull * 1024 * 1024);
    E.SetLoudnessNormalization(false);
    E.SetCrossfadeSeconds(40); // clamped, never a crash
    EXPECT_TRUE(E.GetAudioCacheInfo().Downloads.empty());
}
