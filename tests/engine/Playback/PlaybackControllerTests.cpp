#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <vector>

#include "engine/Public/Cache/AudioCacheManager.h"
#include "engine/Public/Playback/PlaybackController.h"
#include "engine/Public/Playback/PlaybackReporter.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    /** A scripted backend: records loads, fails chosen ids, and ends a track on demand. */
    class FakeBackend final : public IPlaybackBackend {
    public:
        explicit FakeBackend(const char* InName, bool bInReports = false) : Name(InName), bReports(bInReports) {}

        const char* GetName() const override { return Name; }
        Result<void> Load(const std::string& VideoId) override {
            std::scoped_lock Lock(Mutex);
            Loads.push_back(VideoId);
            if (const auto It = Failures.find(VideoId); It != Failures.end()) {
                return MakeError(It->second, "scripted failure");
            }
            State = PlayerState::Paused;
            Position = 0ms;
            return {};
        }
        Result<void> LoadSource(std::shared_ptr<IByteSource>) override {
            std::scoped_lock Lock(Mutex);
            Loads.push_back("cache");
            State = PlayerState::Paused;
            return {};
        }
        void Play() override { std::scoped_lock Lock(Mutex); State = PlayerState::Playing; }
        void Pause() override { std::scoped_lock Lock(Mutex); State = PlayerState::Paused; }
        void Seek(std::chrono::milliseconds P) override { std::scoped_lock Lock(Mutex); Position = P; }
        void Stop() override { std::scoped_lock Lock(Mutex); State = PlayerState::Idle; }
        void SetVolume(float) override {}
        PlayerState GetState() const override { std::scoped_lock Lock(Mutex); return State; }
        std::chrono::milliseconds GetPosition() const override { std::scoped_lock Lock(Mutex); return Position; }
        std::chrono::milliseconds GetDuration() const override { return 200s; }
        bool SupportsRateControl() const override { return true; }
        void SetStateCallback(StateCallback C) override { std::scoped_lock Lock(Mutex); Callback = std::move(C); }
        const PlaybackTracking* GetTracking() const override { return bReports ? &Tracking : nullptr; }

        /** Simulates the track playing to its end. */
        void FinishTrack() {
            StateCallback C;
            {
                std::scoped_lock Lock(Mutex);
                State = PlayerState::Ended;
                C = Callback;
            }
            if (C) { C(PlayerState::Ended); }
        }
        void SetPosition(std::chrono::milliseconds P) { std::scoped_lock Lock(Mutex); Position = P; }
        std::vector<std::string> GetLoads() const { std::scoped_lock Lock(Mutex); return Loads; }

        std::map<std::string, ErrorCode> Failures;
        PlaybackTracking Tracking{"https://s.youtube.com/api/stats/playback?docid=x", "https://s.youtube.com/api/stats/watchtime?docid=x"};

    private:
        const char* Name;
        bool bReports;
        mutable std::mutex Mutex;
        std::vector<std::string> Loads;
        PlayerState State = PlayerState::Idle;
        std::chrono::milliseconds Position{0};
        StateCallback Callback;
    };

    std::vector<Track> Tracks(std::initializer_list<const char*> Ids) {
        std::vector<Track> Out;
        for (const char* Id : Ids) {
            Out.push_back(Track{.VideoId = Id, .Title = std::string("Song ") + Id, .DurationSeconds = 200});
        }
        return Out;
    }

    std::unique_ptr<AudioCacheManager> TempCache(const char* Name) {
        const auto Dir = std::filesystem::temp_directory_path() / Name;
        std::filesystem::remove_all(Dir);
        auto Cache = AudioCacheManager::Create(Dir / "audio", Dir / "key.bin", 100ull * 1024 * 1024);
        return Cache ? std::move(*Cache) : nullptr;
    }

    const std::vector<std::uint8_t> FakeFile(4096, 0x42);
} // namespace

TEST(PlaybackController, PlaysAdvancesOnEndAndReportsNativePlays) {
    QueueModel Queue;
    Queue.SetQueue(Tracks({"aaaaaaaaaaa", "bbbbbbbbbbb"}), 0, {});
    FakeBackend Native("native", /*bReports*/ true);
    std::atomic<int> Pings{0};
    PlaybackReporter Reporter([&](const std::string&) -> Result<void> { ++Pings; return {}; });
    PlaybackController C(Queue, {.Native = &Native, .Reporter = &Reporter});

    C.PlayCurrent();
    C.WaitIdle();
    EXPECT_EQ(C.GetSnapshot().State, PlayerState::Playing);
    EXPECT_EQ(C.GetSnapshot().Source, "native");
    EXPECT_EQ(C.GetSnapshot().Current->Song.VideoId, "aaaaaaaaaaa");

    Native.FinishTrack();
    C.WaitIdle();
    EXPECT_EQ(Native.GetLoads(), (std::vector<std::string>{"aaaaaaaaaaa", "bbbbbbbbbbb"}));
    EXPECT_EQ(C.GetSnapshot().Current->Song.VideoId, "bbbbbbbbbbb");

    Native.FinishTrack(); // end of queue, repeat off
    C.WaitIdle();
    EXPECT_FALSE(C.GetSnapshot().Current.has_value());
    EXPECT_EQ(C.GetSnapshot().State, PlayerState::Idle);
    Reporter.Flush();
    EXPECT_EQ(Pings.load(), 2); // one playback ping per play
}

TEST(PlaybackController, RetriesOnTheFallbackOnlyWhereItCanHelp) {
    QueueModel Queue;
    Queue.SetQueue(Tracks({"sabronly000", "regionlock0", "okokokokok0"}), 0, {});
    FakeBackend Native("native");
    FakeBackend Fallback("fallback");
    Native.Failures["sabronly000"] = ErrorCode::NeedsFallback;
    Native.Failures["regionlock0"] = ErrorCode::RegionRestricted;
    Fallback.Failures["regionlock0"] = ErrorCode::RegionRestricted;
    PlaybackController C(Queue, {.Native = &Native, .GetFallback = [&] { return static_cast<IPlaybackBackend*>(&Fallback); }});

    C.PlayCurrent();
    C.WaitIdle();
    EXPECT_EQ(C.GetSnapshot().Source, "fallback");
    EXPECT_EQ(Fallback.GetLoads(), (std::vector<std::string>{"sabronly000"}));

    Fallback.FinishTrack(); // region-locked: not retried on the fallback, skipped to the next
    C.WaitIdle();
    EXPECT_EQ(Fallback.GetLoads().size(), 1u);
    EXPECT_EQ(C.GetSnapshot().Current->Song.VideoId, "okokokokok0");
    EXPECT_EQ(C.GetSnapshot().Source, "native");
}

TEST(PlaybackController, OfflinePlaysCachedTracksAndSkipsTheRest) {
    auto Cache = TempCache("ytm-controller-offline");
    ASSERT_TRUE(Cache);
    ASSERT_TRUE(Cache->Store("cachedtrack", FakeFile, 140));
    QueueModel Queue;
    Queue.SetQueue(Tracks({"notcached00", "cachedtrack"}), 0, {});
    FakeBackend Native("native");
    std::atomic<bool> bOnline{false};
    PlaybackController C(Queue, {.Native = &Native, .Cache = Cache.get(), .IsOnline = [&] { return bOnline.load(); }});

    EXPECT_FALSE(C.IsPlayable("notcached00")); // greyed out in the UI (5.7.3)
    EXPECT_TRUE(C.IsPlayable("cachedtrack"));
    C.PlayCurrent();
    C.WaitIdle();
    EXPECT_EQ(C.GetSnapshot().Current->Song.VideoId, "cachedtrack");
    EXPECT_EQ(C.GetSnapshot().Source, "cache");
    EXPECT_FALSE(C.GetSnapshot().bOnline);
    EXPECT_EQ(Native.GetLoads(), (std::vector<std::string>{"cache"})); // never tried the network
    bOnline = true;
    EXPECT_TRUE(C.IsPlayable("notcached00"));
}

TEST(PlaybackController, PrefetchesUpcomingTracksIntoTheCache) {
    auto Cache = TempCache("ytm-controller-prefetch");
    ASSERT_TRUE(Cache);
    QueueModel Queue;
    Queue.SetQueue(Tracks({"current0000", "next1111111", "brokenstrm0", "next3333333", "later444444"}), 0, {});
    FakeBackend Native("native");
    std::mutex Mutex;
    std::vector<std::string> Downloads;
    auto Download = [&](const std::string& Id, const std::stop_token&) -> Result<DownloadedTrack> {
        {
            std::scoped_lock Lock(Mutex);
            Downloads.push_back(Id);
        }
        if (Id == "brokenstrm0") {
            return MakeError(ErrorCode::HttpError, "403", 403);
        }
        return DownloadedTrack{FakeFile, 140};
    };
    PlaybackController C(Queue, {.Native = &Native, .Cache = Cache.get(), .Download = Download, .PrefetchCount = 2});

    C.PlayCurrent();
    C.WaitIdle();
    EXPECT_TRUE(Cache->IsCached("next1111111"));
    EXPECT_FALSE(Cache->IsCached("brokenstrm0"));
    EXPECT_FALSE(Cache->IsCached("later444444")); // only 2 ahead

    Native.FinishTrack(); // now playing next1111111 from the cache; plan: brokenstrm0 (failed before), next3333333
    C.WaitIdle();
    EXPECT_EQ(C.GetSnapshot().Source, "cache");
    EXPECT_TRUE(Cache->IsCached("next3333333"));
    std::scoped_lock Lock(Mutex);
    EXPECT_EQ(std::count(Downloads.begin(), Downloads.end(), "brokenstrm0"), 1); // failures aren't retried
    EXPECT_EQ(std::count(Downloads.begin(), Downloads.end(), "current0000"), 0);
}

TEST(PlaybackController, PreviousRestartsAfterThreeSeconds) {
    QueueModel Queue;
    Queue.SetQueue(Tracks({"aaaaaaaaaaa", "bbbbbbbbbbb"}), 1, {});
    FakeBackend Native("native");
    PlaybackController C(Queue, {.Native = &Native});
    C.PlayCurrent();
    C.WaitIdle();
    Native.SetPosition(10s);
    C.Previous();
    C.WaitIdle();
    EXPECT_EQ(Native.GetPosition(), 0ms);
    EXPECT_EQ(C.GetSnapshot().Current->Song.VideoId, "bbbbbbbbbbb");
    C.Previous(); // now under 3 s: go back a track
    C.WaitIdle();
    EXPECT_EQ(C.GetSnapshot().Current->Song.VideoId, "aaaaaaaaaaa");
}
