#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <vector>

#include "engine/Public/Cache/AudioCacheManager.h"
#include "engine/Public/Playback/PlaybackController.h"
#include "engine/Public/Playback/PlaybackReporter.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    /** A scripted backend: records loads, fails chosen ids, and ends a track on demand. */
    class FakeBackend final : public IPlaybackBackend {
    public:
        explicit FakeBackend(const char* InName, bool bInReports = false) : Name(InName), bReports(bInReports) {}

        const char* GetName() const override { return Name; }
        Result<void> Load(const std::string& VideoId) override {
            std::unique_lock Lock(Mutex);
            Loads.push_back(VideoId);
            // Hold(): loads block here (a slow stream resolve) until Release().
            ++LoadsStarted;
            GateCv.notify_all();
            GateCv.wait(Lock, [&] { return !bHeld; });
            if (const auto It = Failures.find(VideoId); It != Failures.end()) {
                return MakeError(It->second, "scripted failure");
            }
            State = PlayerState::Paused;
            Position = 0ms;
            return {};
        }
        Result<void> LoadSource(std::shared_ptr<IByteSource>, std::optional<double> LoudnessDb) override {
            std::scoped_lock Lock(Mutex);
            Loads.push_back("cache");
            SourceLoudness.push_back(LoudnessDb);
            State = PlayerState::Paused;
            return {};
        }
        void Play() override { std::scoped_lock Lock(Mutex); State = PlayerState::Playing; }
        void Pause() override { std::scoped_lock Lock(Mutex); State = PlayerState::Paused; }
        void Seek(std::chrono::milliseconds P) override { std::scoped_lock Lock(Mutex); Position = P; }
        void Stop() override { std::scoped_lock Lock(Mutex); State = PlayerState::Idle; }
        void SetVolume(float V) override { std::scoped_lock Lock(Mutex); Volumes.push_back(V); }
        std::vector<float> GetVolumes() const { std::scoped_lock Lock(Mutex); return Volumes; }
        PlayerState GetState() const override { std::scoped_lock Lock(Mutex); return State; }
        std::chrono::milliseconds GetPosition() const override { std::scoped_lock Lock(Mutex); return Position; }
        std::chrono::milliseconds GetDuration() const override { return 200s; }
        bool SupportsRateControl() const override { return true; }
        void SetStateCallback(StateCallback C) override { std::scoped_lock Lock(Mutex); Callback = std::move(C); }
        const PlaybackTracking* GetTracking() const override { return bReports ? &Tracking : nullptr; }
        std::vector<std::pair<double, double>> GetBufferedRanges() const override { std::scoped_lock Lock(Mutex); return Buffered; }
        void SetOutputDevice(const std::string& Id) override { std::scoped_lock Lock(Mutex); Devices.push_back(Id); }
        void SetBuffered(std::vector<std::pair<double, double>> Ranges) { std::scoped_lock Lock(Mutex); Buffered = std::move(Ranges); }
        std::vector<std::string> GetDevices() const { std::scoped_lock Lock(Mutex); return Devices; }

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
        /** Makes the following loads block until Release(). */
        void Hold() { std::scoped_lock Lock(Mutex); bHeld = true; }
        void Release() { { std::scoped_lock Lock(Mutex); bHeld = false; } GateCv.notify_all(); }
        /** Waits until Count loads have started (they may be blocked by Hold()). */
        void WaitForLoads(int Count) { std::unique_lock Lock(Mutex); GateCv.wait(Lock, [&] { return LoadsStarted >= Count; }); }
        std::vector<std::string> GetLoads() const { std::scoped_lock Lock(Mutex); return Loads; }
        /** The loudness each LoadSource was given. */
        std::vector<std::optional<double>> GetSourceLoudness() const { std::scoped_lock Lock(Mutex); return SourceLoudness; }

        std::map<std::string, ErrorCode> Failures;
        PlaybackTracking Tracking{"https://s.youtube.com/api/stats/playback?docid=x", "https://s.youtube.com/api/stats/watchtime?docid=x"};

    private:
        const char* Name;
        bool bReports;
        mutable std::mutex Mutex;
        std::condition_variable GateCv;
        bool bHeld = false;
        int LoadsStarted = 0;
        std::vector<std::string> Loads;
        std::vector<std::optional<double>> SourceLoudness;
        PlayerState State = PlayerState::Idle;
        std::chrono::milliseconds Position{0};
        StateCallback Callback;
        std::vector<std::pair<double, double>> Buffered;
        std::vector<std::string> Devices;
        std::vector<float> Volumes;
    };

    std::vector<Track> Tracks(std::initializer_list<const char*> Ids) {
        std::vector<Track> Out;
        for (const char* Id : Ids) {
            Out.push_back(Track{.VideoId = Id, .Title = std::string("Song ") + Id, .DurationSeconds = 200});
        }
        return Out;
    }

    std::unique_ptr<AudioCacheManager> TempCache(const char* Name) {
        const auto Dir = Testing::TestTempDir(Name);
        std::filesystem::remove_all(Dir);
        auto Cache = AudioCacheManager::Create(Dir / "audio", Dir / "key.bin", 100ull * 1024 * 1024);
        return Cache ? std::move(*Cache) : nullptr;
    }

    const std::vector<std::uint8_t> FakeFile(4096, 0x42);
} // namespace

TEST(PlaybackController, LivePositionReadsTheNativeClockBetweenTicks) {
    QueueModel Queue;
    Queue.SetQueue(Tracks({"aaaaaaaaaaa"}), 0, {});
    FakeBackend Native("native");
    PlaybackController C(Queue, {.Native = &Native});
    EXPECT_EQ(C.GetLivePosition(), 0ms) << "idle";
    C.PlayCurrent();
    C.WaitIdle();
    Native.SetPosition(12'345ms); // the audio clock moved; no snapshot was published since
    EXPECT_EQ(C.GetLivePosition(), 12'345ms);
    C.Stop();
    C.WaitIdle();
    Native.SetPosition(99'000ms);
    EXPECT_EQ(C.GetLivePosition(), 0ms) << "a stopped track's clock is not reported";

    QueueModel FallbackQueue;
    FallbackQueue.SetQueue(Tracks({"bbbbbbbbbbb"}), 0, {});
    FakeBackend Native2("native");
    FakeBackend Fallback("fallback");
    PlaybackController F(FallbackQueue, {.Native = &Native2, .GetFallback = [&]() -> IPlaybackBackend* { return &Fallback; }, .Choice = BackendChoice::Fallback});
    F.PlayCurrent();
    F.WaitIdle();
    Native2.SetPosition(77'000ms);
    EXPECT_EQ(F.GetLivePosition(), 0ms) << "on the fallback: the last published position, never the idle native clock";
}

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

TEST(PlaybackController, ReportsCachedPlaysWithFetchedTrackingWhenOnline) {
    auto Cache = TempCache("ytm-controller-cached-report");
    ASSERT_TRUE(Cache);
    ASSERT_TRUE(Cache->Store("cachedtrack", FakeFile, 140));
    QueueModel Queue;
    Queue.SetQueue(Tracks({"cachedtrack"}), 0, {});
    FakeBackend Native("native", /*bReports*/ true);
    std::atomic<int> Pings{0};
    std::vector<std::string> PingedUrls;
    std::mutex PingMutex;
    PlaybackReporter Reporter([&](const std::string& Url) -> Result<void> {
        std::scoped_lock Lock(PingMutex);
        PingedUrls.push_back(Url);
        ++Pings;
        return {};
    });
    std::atomic<bool> bOnline{true};
    std::vector<std::string> Fetched;
    PlaybackController C(Queue, {.Native = &Native,
                                 .Cache = Cache.get(),
                                 .Reporter = &Reporter,
                                 .FetchTracking = [&](const std::string& Id) -> Result<PlaybackTracking> {
                                     Fetched.push_back(Id);
                                     return PlaybackTracking{.PlaybackUrl = "https://music.youtube.com/api/stats/playback?docid=" + Id};
                                 },
                                 .IsOnline = [&] { return bOnline.load(); }});

    C.PlayCurrent();
    C.WaitIdle();
    EXPECT_EQ(C.GetSnapshot().Source, "cache");
    EXPECT_EQ(Fetched, (std::vector<std::string>{"cachedtrack"}));
    Reporter.Flush();
    EXPECT_EQ(Pings.load(), 1);

    // Offline: the cached play still plays, nothing is fetched or reported.
    bOnline = false;
    C.PlayIndex(0);
    C.WaitIdle();
    Reporter.Flush();
    EXPECT_EQ(Fetched.size(), 1u);
    EXPECT_EQ(Pings.load(), 1);
}

TEST(PlaybackController, PublishesBufferedRangesAndForwardsTheOutputDevice) {
    QueueModel Queue;
    Queue.SetQueue(Tracks({"aaaaaaaaaaa"}), 0, {});
    FakeBackend Native("native");
    PlaybackController C(Queue, {.Native = &Native});
    EXPECT_TRUE(C.GetSnapshot().BufferedRanges.empty());

    Native.SetBuffered({{0.0, 0.25}, {0.5, 0.75}});
    C.PlayCurrent();
    C.WaitIdle();
    const std::vector<std::pair<double, double>> Expected = {{0.0, 0.25}, {0.5, 0.75}};
    EXPECT_EQ(C.GetSnapshot().BufferedRanges, Expected);

    C.SetOutputDevice("dev-1");
    C.SetOutputDevice(""); // back to the system default
    C.WaitIdle();
    EXPECT_EQ(Native.GetDevices(), (std::vector<std::string>{"dev-1", ""}));

    C.Stop();
    C.WaitIdle();
    EXPECT_TRUE(C.GetSnapshot().BufferedRanges.empty()); // nothing active, nothing buffered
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
    // The skipped track is remembered for the UI's region-unavailable state (v3); the error
    // itself is cleared because the next track plays.
    EXPECT_EQ(C.GetSnapshot().UnavailableVideoIds, (std::vector<std::string>{"regionlock0"}));
    EXPECT_TRUE(C.GetSnapshot().LastError.empty());
    EXPECT_EQ(C.GetSnapshot().LastErrorCode, ErrorCode::None);
}

TEST(PlaybackController, ReportsTheCodeAndIdOfTheLastFailure) {
    QueueModel Queue;
    Queue.SetQueue(Tracks({"unplayable0"}), 0, {});
    FakeBackend Native("native");
    Native.Failures["unplayable0"] = ErrorCode::Unplayable;
    PlaybackController C(Queue, {.Native = &Native});
    C.PlayCurrent();
    C.WaitIdle();
    const PlaybackSnapshot S = C.GetSnapshot();
    EXPECT_EQ(S.LastErrorCode, ErrorCode::Unplayable);
    EXPECT_EQ(S.LastErrorVideoId, "unplayable0");
    EXPECT_FALSE(S.LastError.empty());
    EXPECT_EQ(S.UnavailableVideoIds, (std::vector<std::string>{"unplayable0"}));
    C.PlayCurrent(); // the same failure again isn't listed twice
    C.WaitIdle();
    EXPECT_EQ(C.GetSnapshot().UnavailableVideoIds.size(), 1u);
}

// Sign-out destroys the fallback: the controller must stop it, unhook, and ask for a new one later.
TEST(PlaybackController, DetachFallbackStopsUnhooksAndReacquires) {
    QueueModel Queue;
    Queue.SetQueue(Tracks({"aaaaaaaaaaa", "bbbbbbbbbbb"}), 0, {});
    FakeBackend Native("native");
    auto First = std::make_unique<FakeBackend>("fallback");
    FakeBackend Second("fallback");
    std::atomic<int> Acquired{0};
    std::atomic<IPlaybackBackend*> Current{First.get()};
    std::vector<InstanceEndReason> Ended;
    std::mutex EndedMutex;
    PlaybackController C(Queue, {.Native = &Native,
                                 .GetFallback = [&]() -> IPlaybackBackend* { ++Acquired; return Current.load(); },
                                 .Choice = BackendChoice::Fallback,
                                 .OnInstance = [&](const PlaybackInstanceEvent& E) {
                                     if (E.Type == PlaybackInstanceEvent::Kind::Ended) {
                                         std::scoped_lock Lock(EndedMutex);
                                         Ended.push_back(E.Reason);
                                     }
                                 }});
    C.PlayCurrent();
    C.WaitIdle();
    ASSERT_EQ(C.GetSnapshot().State, PlayerState::Playing);
    ASSERT_EQ(C.GetSnapshot().Source, "fallback");

    C.DetachFallback();
    EXPECT_EQ(First->GetState(), PlayerState::Idle);
    {
        std::scoped_lock Lock(EndedMutex);
        ASSERT_EQ(Ended.size(), 1u);
        EXPECT_EQ(Ended[0], InstanceEndReason::Stopped);
    }
    First->FinishTrack(); // callback removed: must not advance the queue
    C.WaitIdle();
    EXPECT_EQ(Queue.GetCurrentIndex(), 0u);
    First.reset(); // the owner may now destroy it

    Current.store(&Second);
    C.PlayCurrent();
    C.WaitIdle();
    EXPECT_EQ(Second.GetLoads(), (std::vector<std::string>{"aaaaaaaaaaa"}));
    Second.FinishTrack(); // the new fallback is hooked
    C.WaitIdle();
    EXPECT_EQ(C.GetSnapshot().Current->Song.VideoId, "bbbbbbbbbbb");
    EXPECT_GE(Acquired.load(), 2);
}

// 1.0.1: mute must hold on the fallback. Every volume the controller hands the backend while
// muted is 0: on each new track, across pause and resume, and when a Connect fade ends.
TEST(PlaybackController, MuteHoldsOnTheFallbackAcrossTracksPausesAndFades) {
    QueueModel Queue;
    Queue.SetQueue(Tracks({"aaaaaaaaaaa", "bbbbbbbbbbb"}), 0, {});
    FakeBackend Native("native");
    FakeBackend Fallback("fallback");
    PlaybackController C(Queue, {.Native = &Native, .GetFallback = [&]() -> IPlaybackBackend* { return &Fallback; }, .Choice = BackendChoice::Fallback});
    C.SetVolume(0.0f); // the app mutes by sending 0
    C.PlayCurrent();
    C.WaitIdle();
    ASSERT_EQ(C.GetSnapshot().Source, "fallback");
    C.TogglePause(); // pause
    C.TogglePause(); // and resume
    C.SetFadeGain(0.5f); // a Connect handoff fades...
    C.SetFadeGain(1.0f); // ...and restores the gain, never the user's volume
    Fallback.FinishTrack();
    C.WaitIdle();
    EXPECT_EQ(C.GetSnapshot().Current->Song.VideoId, "bbbbbbbbbbb");
    const std::vector<float> Volumes = Fallback.GetVolumes();
    ASSERT_GE(Volumes.size(), 4u) << "applied on each load and each fade step";
    for (const float V : Volumes) {
        EXPECT_EQ(V, 0.0f);
    }
    C.SetVolume(0.4f); // unmute
    C.WaitIdle();
    EXPECT_FLOAT_EQ(Fallback.GetVolumes().back(), 0.4f);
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
    EXPECT_EQ(Native.GetSourceLoudness(), (std::vector<std::optional<double>>{std::nullopt})) << "stored without a loudness: none is made up";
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
        return DownloadedTrack{FakeFile, 140, -6.5};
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
    // The prefetched copy kept the stream's loudness, so the cached play is normalised too.
    ASSERT_EQ(Native.GetSourceLoudness().size(), 1u);
    EXPECT_EQ(Native.GetSourceLoudness()[0], std::optional<double>(-6.5));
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
    C.Seek(10s); // Previous decides from the published position
    C.WaitIdle();
    C.Previous();
    C.WaitIdle();
    EXPECT_EQ(Native.GetPosition(), 0ms);
    EXPECT_EQ(C.GetSnapshot().Current->Song.VideoId, "bbbbbbbbbbb");
    C.Previous(); // now under 3 s: go back a track
    C.WaitIdle();
    EXPECT_EQ(C.GetSnapshot().Current->Song.VideoId, "aaaaaaaaaaa");
}

TEST(PlaybackController, NextShowsTheNewTrackAsLoadingBeforeItsStreamResolves) {
    QueueModel Queue;
    Queue.SetQueue(Tracks({"aaaaaaaaaaa", "bbbbbbbbbbb"}), 0, {});
    FakeBackend Native("native");
    PlaybackController C(Queue, {.Native = &Native});
    std::vector<std::pair<std::string, PlayerState>> Seen;
    std::mutex SeenMutex;
    C.SetChangeCallback([&](const PlaybackSnapshot& S) {
        std::scoped_lock Lock(SeenMutex);
        Seen.emplace_back(S.Current ? S.Current->Song.VideoId : "", S.State);
    });
    C.PlayCurrent();
    C.WaitIdle();

    Native.Hold(); // the next resolve takes "forever"
    C.Next();
    // Before Next() returned, the new track was published as Loading on this thread.
    {
        std::scoped_lock Lock(SeenMutex);
        ASSERT_FALSE(Seen.empty());
        EXPECT_EQ(Seen.back(), (std::pair<std::string, PlayerState>{"bbbbbbbbbbb", PlayerState::Loading}));
    }
    EXPECT_EQ(C.GetSnapshot().Current->Song.VideoId, "bbbbbbbbbbb");
    EXPECT_EQ(C.GetSnapshot().State, PlayerState::Loading);
    EXPECT_EQ(C.GetSnapshot().Duration, 200s); // from the queue item, before the backend knows
    Native.WaitForLoads(2);
    EXPECT_EQ(C.GetSnapshot().State, PlayerState::Loading); // ticks don't overwrite it with the old track
    Native.Release();
    C.WaitIdle();
    EXPECT_EQ(C.GetSnapshot().State, PlayerState::Playing);
    EXPECT_EQ(C.GetSnapshot().Current->Song.VideoId, "bbbbbbbbbbb");
}

TEST(PlaybackController, RapidNextsResolveOnlyTheNewestTrack) {
    QueueModel Queue;
    Queue.SetQueue(Tracks({"aaaaaaaaaaa", "bbbbbbbbbbb", "ccccccccccc", "ddddddddddd", "eeeeeeeeeee"}), 0, {});
    FakeBackend Native("native");
    PlaybackController C(Queue, {.Native = &Native});
    Native.Hold();
    C.PlayCurrent();
    Native.WaitForLoads(1); // "a" is resolving
    for (int I = 0; I < 4; ++I) {
        C.Next();
    }
    EXPECT_EQ(C.GetSnapshot().Current->Song.VideoId, "eeeeeeeeeee"); // the bar is already on the last press
    Native.Release();
    C.WaitIdle();
    // "a" finished resolving but was superseded (not played); b, c and d were never resolved.
    EXPECT_EQ(Native.GetLoads(), (std::vector<std::string>{"aaaaaaaaaaa", "eeeeeeeeeee"}));
    EXPECT_EQ(C.GetSnapshot().Current->Song.VideoId, "eeeeeeeeeee");
    EXPECT_EQ(C.GetSnapshot().State, PlayerState::Playing);
    EXPECT_EQ(Queue.GetCurrentIndex(), 4u);
}

TEST(PlaybackController, StopCancelsAQueuedLoad) {
    QueueModel Queue;
    Queue.SetQueue(Tracks({"aaaaaaaaaaa", "bbbbbbbbbbb"}), 0, {});
    FakeBackend Native("native");
    PlaybackController C(Queue, {.Native = &Native});
    Native.Hold();
    C.PlayCurrent();
    Native.WaitForLoads(1);
    C.Next();
    C.Stop();
    Native.Release();
    C.WaitIdle();
    EXPECT_EQ(Native.GetLoads(), (std::vector<std::string>{"aaaaaaaaaaa"}));
    EXPECT_NE(C.GetSnapshot().State, PlayerState::Playing);
    EXPECT_NE(C.GetSnapshot().State, PlayerState::Loading);
}

TEST(PlaybackController, EmitsPlayInstancesWithRenderedTimeSeeksAndEndReasons) {
    QueueModel Queue;
    Queue.SetQueue(Tracks({"aaaaaaaaaaa", "bbbbbbbbbbb"}), 0, {});
    FakeBackend Native("native");
    std::mutex Mutex;
    std::vector<PlaybackInstanceEvent> Events;
    PlaybackController C(Queue, {.Native = &Native, .OnInstance = [&](const PlaybackInstanceEvent& E) {
                                     std::scoped_lock Lock(Mutex);
                                     Events.push_back(E);
                                 }});
    using K = PlaybackInstanceEvent::Kind;
    C.PlayCurrent();
    C.WaitIdle();
    Native.SetPosition(2s);
    C.Seek(10s); // 2 s heard, then a user seek (not progress)
    C.WaitIdle();
    Native.SetPosition(12s);
    C.Next(); // 2 more seconds, then skipped
    C.WaitIdle();
    Native.SetPosition(1500ms);
    Native.FinishTrack(); // b completes
    C.WaitIdle();

    std::scoped_lock Lock(Mutex);
    std::map<std::string, std::int64_t> Heard;
    std::vector<std::pair<K, std::string>> Shape;
    for (const auto& E : Events) {
        if (E.Type == K::Progress) {
            Heard[E.InstanceId] += E.DeltaMs;
        } else {
            Shape.emplace_back(E.Type, E.InstanceId);
        }
    }
    ASSERT_EQ(Shape.size(), 5u); // Started a, Seeked a, Ended a, Started b, Ended b
    EXPECT_EQ(Shape[0].first, K::Started);
    EXPECT_EQ(Shape[1].first, K::Seeked);
    EXPECT_EQ(Shape[2].first, K::Ended);
    EXPECT_EQ(Shape[3].first, K::Started);
    EXPECT_EQ(Shape[4].first, K::Ended);
    const std::string A = Shape[0].second, B = Shape[3].second;
    EXPECT_EQ(A.size(), 16u);
    EXPECT_NE(A, B); // a new id per play
    EXPECT_EQ(Heard[A], 4000); // 0-2 s and 10-12 s; the seeked-over 8 s never count
    EXPECT_EQ(Heard[B], 1500);
    const auto Find = [&](K Type, const std::string& Id) {
        return *std::find_if(Events.begin(), Events.end(), [&](const auto& E) { return E.Type == Type && E.InstanceId == Id; });
    };
    EXPECT_TRUE(Find(K::Seeked, A).bByUser);
    EXPECT_EQ(Find(K::Seeked, A).FromMs, 2000);
    EXPECT_EQ(Find(K::Seeked, A).ToMs, 10000);
    EXPECT_EQ(Find(K::Ended, A).Reason, InstanceEndReason::Skipped);
    EXPECT_EQ(Find(K::Ended, B).Reason, InstanceEndReason::Completed);
    EXPECT_EQ(Find(K::Started, A).Item->Song.VideoId, "aaaaaaaaaaa");
}
