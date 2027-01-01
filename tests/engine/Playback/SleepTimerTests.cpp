#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Playback/SleepTimer.h"

// The sleep timer (Engine API v22, ROADMAP 14.8.3, ADR-0344 / ADR-0345) with a fake clock and
// manual ticks. The controller's side (sleep gain, stop after the track) is in
// PlaybackControllerTests.cpp.

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    /** A SleepTimer with no thread, a hand-moved clock and every hook recorded. */
    struct Rig {
        SleepTimer::Clock::time_point Now = SleepTimer::Clock::time_point{} + 1h;
        std::optional<std::chrono::milliseconds> TrackLeft;
        std::vector<float> Gains;
        int Pauses = 0;
        std::vector<bool> StopAfter;
        std::vector<std::pair<SleepTimerState, bool>> Changes;
        SleepTimer Timer{SleepTimer::Hooks{
                             .Now = [this] { return Now; },
                             .TrackRemaining = [this] { return TrackLeft; },
                             .SetGain = [this](const float G) { Gains.push_back(G); },
                             .Pause = [this] { ++Pauses; },
                             .SetStopAfterTrack = [this](const bool B) { StopAfter.push_back(B); },
                             .OnChanged = [this](const SleepTimerState& S, const bool bEnded) { Changes.emplace_back(S, bEnded); },
                         },
                         /*bOwnThread*/ false};

        void Advance(const std::chrono::milliseconds By) {
            Now += By;
            Timer.Tick();
        }
    };
} // namespace

TEST(SleepTimer, GainCurveIsSquaredOverTheLastTenSeconds) {
    EXPECT_FLOAT_EQ(SleepTimer::GainFor(60s), 1.0f);
    EXPECT_FLOAT_EQ(SleepTimer::GainFor(10s), 1.0f);
    EXPECT_FLOAT_EQ(SleepTimer::GainFor(5s), 0.25f);
    EXPECT_FLOAT_EQ(SleepTimer::GainFor(1s), 0.01f);
    EXPECT_FLOAT_EQ(SleepTimer::GainFor(0s), 0.0f);
}

TEST(SleepTimer, DurationCountsDownFadesAndPauses) {
    Rig R;
    R.Timer.Start(2min);
    SleepTimerState S = R.Timer.GetState();
    EXPECT_EQ(S.Mode, SleepTimerMode::Duration);
    EXPECT_EQ(S.Length, 2min);
    EXPECT_EQ(S.Remaining, 2min);
    ASSERT_EQ(R.Changes.size(), 1u);
    EXPECT_TRUE(R.Gains.empty()) << "full volume until the fade";

    // At most one change per second: 1:59.75 and 1:59.5 still round up to 2:00.
    R.Advance(250ms);
    R.Advance(250ms);
    EXPECT_EQ(R.Changes.size(), 1u);
    EXPECT_EQ(R.Timer.GetState().Remaining, 119500ms);
    R.Advance(600ms); // 1:58.9 -> 1:59
    EXPECT_EQ(R.Changes.size(), 2u);

    R.Advance(105s); // 13.9 s left
    EXPECT_FALSE(R.Timer.GetState().bFading);
    R.Advance(8900ms); // 5 s left: fading
    S = R.Timer.GetState();
    EXPECT_TRUE(S.bFading);
    ASSERT_FALSE(R.Gains.empty());
    EXPECT_FLOAT_EQ(R.Gains.back(), 0.25f);
    EXPECT_EQ(R.Pauses, 0);

    R.Advance(5s); // time is up
    EXPECT_EQ(R.Pauses, 1);
    EXPECT_FLOAT_EQ(R.Gains.back(), 1.0f) << "the gain comes back after the pause, for the next play";
    S = R.Timer.GetState();
    EXPECT_EQ(S.Mode, SleepTimerMode::Off);
    ASSERT_FALSE(R.Changes.empty());
    EXPECT_TRUE(R.Changes.back().second) << "the last change says it fired";
    EXPECT_EQ(R.Changes.back().first.Mode, SleepTimerMode::Off);

    const std::size_t Before = R.Changes.size();
    R.Advance(10s); // off: nothing happens
    EXPECT_EQ(R.Changes.size(), Before);
    EXPECT_EQ(R.Pauses, 1);
}

TEST(SleepTimer, CancelDuringTheFadeRestoresTheGain) {
    Rig R;
    R.Timer.Start(12s);
    R.Advance(7s); // 5 s left
    ASSERT_FALSE(R.Gains.empty());
    EXPECT_LT(R.Gains.back(), 1.0f);
    R.Timer.Cancel();
    EXPECT_FLOAT_EQ(R.Gains.back(), 1.0f);
    EXPECT_EQ(R.Timer.GetState().Mode, SleepTimerMode::Off);
    EXPECT_FALSE(R.Changes.back().second) << "cancelled, not fired";
    R.Advance(10s);
    EXPECT_EQ(R.Pauses, 0);
    R.Timer.Cancel(); // no-op when off
}

TEST(SleepTimer, LengthIsClampedAndARestartReplacesTheTimer) {
    Rig R;
    R.Timer.Start(0ms);
    EXPECT_EQ(R.Timer.GetState().Length, std::chrono::milliseconds{SleepTimer::MinLength});
    R.Timer.Start(48h);
    EXPECT_EQ(R.Timer.GetState().Length, std::chrono::milliseconds{SleepTimer::MaxLength});
    R.Timer.Start(30min);
    R.Advance(29min + 55s); // fading
    EXPECT_LT(R.Gains.back(), 1.0f);
    R.Timer.Start(15min); // restart: full volume again
    EXPECT_FLOAT_EQ(R.Gains.back(), 1.0f);
    EXPECT_EQ(R.Timer.GetState().Remaining, 15min);
}

TEST(SleepTimer, EndOfTrackArmsTheControllerAndFadesWithTheTrack) {
    Rig R;
    R.TrackLeft = 90s;
    R.Timer.StartEndOfTrack();
    ASSERT_EQ(R.StopAfter, (std::vector<bool>{true}));
    SleepTimerState S = R.Timer.GetState();
    EXPECT_EQ(S.Mode, SleepTimerMode::EndOfTrack);
    EXPECT_EQ(S.Remaining, 90s);

    R.TrackLeft = 4s;
    R.Advance(250ms);
    EXPECT_TRUE(R.Timer.GetState().bFading);
    EXPECT_FLOAT_EQ(R.Gains.back(), 0.16f);
    // The user skips back to a long track mid-fade: full volume until its own end.
    R.TrackLeft = 3min;
    R.Advance(250ms);
    EXPECT_FLOAT_EQ(R.Gains.back(), 1.0f);
    R.TrackLeft = 2s;
    R.Advance(250ms);
    EXPECT_LT(R.Gains.back(), 0.1f);

    // The controller stopped after the track.
    R.Timer.OnStoppedAfterTrack();
    EXPECT_EQ(R.Timer.GetState().Mode, SleepTimerMode::Off);
    EXPECT_FLOAT_EQ(R.Gains.back(), 1.0f);
    EXPECT_TRUE(R.Changes.back().second);
    EXPECT_EQ(R.Pauses, 0) << "end of track stops through the controller, not a pause";
    EXPECT_EQ(R.StopAfter, (std::vector<bool>{true})) << "the controller's flag was one-shot";
}

TEST(SleepTimer, SwitchingAwayFromEndOfTrackDisarmsTheController) {
    Rig R;
    R.Timer.StartEndOfTrack();
    R.Timer.Start(10min);
    EXPECT_EQ(R.StopAfter, (std::vector<bool>{true, false}));
    R.Timer.StartEndOfTrack();
    R.Timer.Cancel();
    EXPECT_EQ(R.StopAfter, (std::vector<bool>{true, false, true, false}));
    R.Timer.OnStoppedAfterTrack(); // too late: ignored
    EXPECT_FALSE(R.Changes.back().second);
}

TEST(SleepTimer, OwnThreadTicksOnItsOwn) {
    std::atomic<int> Pauses{0};
    std::mutex M;
    std::vector<float> Gains;
    SleepTimer Timer(SleepTimer::Hooks{
        .Now = {},
        .TrackRemaining = {},
        .SetGain = [&](const float G) {
            std::scoped_lock Lock(M);
            Gains.push_back(G);
        },
        .Pause = [&] { ++Pauses; },
        .SetStopAfterTrack = {},
        .OnChanged = {},
    });
    Timer.Start(1s); // the shortest: fades from the start
    const auto Deadline = std::chrono::steady_clock::now() + 5s;
    while (Pauses.load() == 0 && std::chrono::steady_clock::now() < Deadline) {
        std::this_thread::sleep_for(20ms);
    }
    EXPECT_EQ(Pauses.load(), 1);
    EXPECT_EQ(Timer.GetState().Mode, SleepTimerMode::Off);
    std::scoped_lock Lock(M);
    ASSERT_GE(Gains.size(), 2u) << "several fade steps, then full volume";
    EXPECT_FLOAT_EQ(Gains.back(), 1.0f);
}

TEST(SleepTimer, EngineExposesTheTimerAndItsEvents) {
    auto Created = Engine::Create(EngineOptions{.bNullAudio = true, .bRunCanary = false, .bAllowFallback = false});
    ASSERT_TRUE(Created) << Created.error().ToString();
    Engine& E = **Created;
    EXPECT_EQ(E.GetSleepTimer().Mode, SleepTimerMode::Off);
    std::mutex M;
    std::vector<Events::SleepTimerChanged> Seen;
    auto Sub = E.Events().Subscribe<Events::SleepTimerChanged>([&](const Events::SleepTimerChanged& C) {
        std::scoped_lock Lock(M);
        Seen.push_back(C);
    });
    E.SetSleepTimer(30min);
    EXPECT_EQ(E.GetSleepTimer().Mode, SleepTimerMode::Duration);
    EXPECT_EQ(E.GetSleepTimer().Length, 30min);
    E.SetSleepTimerEndOfTrack();
    EXPECT_EQ(E.GetSleepTimer().Mode, SleepTimerMode::EndOfTrack);
    const auto Deadline = std::chrono::steady_clock::now() + 5s;
    while (!E.Playback().IsStopAfterTrack() && std::chrono::steady_clock::now() < Deadline) {
        std::this_thread::sleep_for(10ms);
    }
    EXPECT_TRUE(E.Playback().IsStopAfterTrack());
    E.CancelSleepTimer();
    EXPECT_EQ(E.GetSleepTimer().Mode, SleepTimerMode::Off);
    EXPECT_FALSE(E.Playback().IsStopAfterTrack());
    const auto Until = std::chrono::steady_clock::now() + 5s;
    for (;;) {
        {
            std::scoped_lock Lock(M);
            if (Seen.size() >= 3 || std::chrono::steady_clock::now() > Until) {
                break;
            }
        }
        std::this_thread::sleep_for(10ms);
    }
    std::scoped_lock Lock(M);
    ASSERT_GE(Seen.size(), 3u);
    EXPECT_EQ(Seen.front().State.Mode, SleepTimerMode::Duration);
    EXPECT_EQ(Seen.back().State.Mode, SleepTimerMode::Off);
    EXPECT_FALSE(Seen.back().bEnded);
}
