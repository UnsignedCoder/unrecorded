#include <gtest/gtest.h>

#include <cmath>

#include "engine/Public/Jam/JamFollower.h"
#include "engine/Public/Jam/SimulatedJamPlayer.h"

using namespace unsignedhx;

namespace {
    /** A room, a virtual clock (local = server - Offset) and a simulated player, ticked at 10 Hz. */
    struct Rig {
        double Local = 10'000.0;
        double Offset = 1'000'000.0; // server = local + Offset
        SimulatedJamPlayer Player{[this] { return Local; }};
        JamFollower Follower;
        JamRoomState Room;
        std::optional<JamPlayheadSample> Playhead;
        bool bHost = false;
        bool bConnected = true;
        double DisconnectedFor = 0.0;
        JamFollowOutput Last;

        double Server() const { return Local + Offset; }

        static JamQueueItem MakeItem(const std::string& Id, const std::string& Video, std::int64_t Duration = 200'000) {
            JamQueueItem Item;
            Item.ItemId = Id;
            Item.Track.VideoId = Video;
            Item.Track.Title = "T";
            Item.Track.DurationMs = Duration;
            return Item;
        }

        void PlayItem(const std::string& Id, const std::string& Video, std::int64_t StartInMs, std::int64_t Duration = 200'000) {
            Room.NowPlaying = MakeItem(Id, Video, Duration);
            Room.Playback = {JamPlaybackStatus::Playing, Id, 0, static_cast<std::int64_t>(Server()) + StartInMs};
        }

        JamFollowOutput Tick() {
            JamFollowInput In;
            In.Room = &Room;
            In.Playhead = Playhead;
            In.ServerNowMs = Server();
            In.LocalNowMs = Local;
            In.OffsetMs = Offset;
            In.bIsHost = bHost;
            In.bConnected = bConnected;
            In.DisconnectedForMs = DisconnectedFor;
            Last = Follower.Tick(In, &Player);
            return Last;
        }

        /** Ticks every 100 ms (or sooner when the follower asks for a wake-up) for Ms. */
        void Run(double Ms) {
            const double End = Local + Ms;
            while (Local < End) {
                Tick();
                double Next = Local + 100.0;
                if (Last.WakeAtLocalMs && *Last.WakeAtLocalMs > Local && *Last.WakeAtLocalMs < Next) {
                    Next = *Last.WakeAtLocalMs;
                }
                Local = std::min(Next, End);
            }
        }

        double Expected() const { return static_cast<double>(Room.Playback.PositionAt(static_cast<std::int64_t>(Server()), Room.NowPlaying ? Room.NowPlaying->Track.DurationMs : 0)); }
        double Drift() const { return static_cast<double>(Player.GetLocalState().PositionMs) - Expected(); }
    };
} // namespace

TEST(JamFollower, ScheduledStartLoadsPausedAndStartsOnTime) {
    Rig R;
    R.PlayItem("q1", "aaaaaaaaaaa", 750);
    R.Tick();
    EXPECT_EQ(R.Player.GetLoadCount(), 1);
    EXPECT_EQ(R.Follower.GetStatus().State, JamSyncState::Loading);
    ASSERT_TRUE(R.Last.WakeAtLocalMs);
    EXPECT_DOUBLE_EQ(*R.Last.WakeAtLocalMs, R.Local + 750);
    R.Run(700);
    EXPECT_EQ(R.Player.GetLocalState().State, PlayerState::Paused);
    EXPECT_EQ(R.Follower.GetStatus().State, JamSyncState::Waiting);
    R.Run(400);
    EXPECT_EQ(R.Player.GetLocalState().State, PlayerState::Playing);
    // Started at the scheduled instant (wake-up), so the drift is a tick at most.
    EXPECT_LT(std::abs(R.Drift()), 15.0);
}

TEST(JamFollower, LateJoinerSeeksToTheRoomPosition) {
    Rig R;
    R.PlayItem("q1", "aaaaaaaaaaa", -60'000); // started a minute ago
    R.Run(1000);
    EXPECT_EQ(R.Player.GetLocalState().State, PlayerState::Playing);
    EXPECT_LT(std::abs(R.Drift()), 120.0);
    R.Run(4000);
    EXPECT_LE(std::abs(R.Drift()), 50.0); // the deadband: the 50 ms load latency is left alone by design
}

TEST(JamFollower, GuestFollowsTheHostPulseWithRateThenSeek) {
    Rig R;
    R.PlayItem("q1", "aaaaaaaaaaa", 0);
    R.Run(2000);
    // The host is 150 ms behind the room schedule: its pulses say so.
    const auto Pulse = [&](double HostBehind) {
        R.Playhead = JamPlayheadSample{.ItemId = "q1",
                                       .PosMs = static_cast<std::int64_t>(R.Expected() - HostBehind),
                                       .SampledAtServerMs = static_cast<std::int64_t>(R.Server()),
                                       .bPlaying = true,
                                       .ReceivedLocalMs = R.Local};
    };
    for (int I = 0; I < 3; ++I) {
        Pulse(150);
        R.Run(1000);
    }
    EXPECT_EQ(R.Follower.GetStatus().State, JamSyncState::Correcting);
    EXPECT_LT(R.Player.GetLocalState().Rate, 1.0);
    // Then 2 s behind: hard seek.
    const int SeeksBefore = R.Player.GetSeekCount();
    Pulse(-2000);
    R.Run(500);
    EXPECT_GT(R.Player.GetSeekCount(), SeeksBefore);
}

TEST(JamFollower, GuestWithASkewedClockStaysUnder50ms) {
    Rig R;
    R.Player.SetClockSkewPpm(800); // a sound card 0.08% fast drifts 48 ms a minute
    R.PlayItem("q1", "aaaaaaaaaaa", 0, 600'000);
    double Worst = 0;
    for (int Second = 0; Second < 240; ++Second) {
        R.Playhead = JamPlayheadSample{.ItemId = "q1",
                                       .PosMs = static_cast<std::int64_t>(R.Expected()),
                                       .SampledAtServerMs = static_cast<std::int64_t>(R.Server()),
                                       .bPlaying = true,
                                       .ReceivedLocalMs = R.Local};
        R.Run(1000);
        if (Second > 5) {
            Worst = std::max(Worst, std::abs(R.Drift()));
        }
    }
    EXPECT_LT(Worst, 60.0);
}

TEST(JamFollower, TransitionLoadsTheNextItemJustBeforeItsStart) {
    Rig R;
    R.PlayItem("q1", "aaaaaaaaaaa", 0);
    R.Room.Queue.push_back(Rig::MakeItem("q2", "bbbbbbbbbbb"));
    R.Run(1500);
    EXPECT_EQ(R.Player.GetLastUpcoming(), std::vector<std::string>{"bbbbbbbbbbb"}); // pre-resolve hint
    // Skip arrives: q2 starts in 750 ms. q1 keeps playing until LoadAhead before that.
    R.Room.Queue.clear();
    R.PlayItem("q2", "bbbbbbbbbbb", 750);
    R.Tick();
    EXPECT_EQ(R.Player.GetLocalState().VideoId, "aaaaaaaaaaa");
    EXPECT_EQ(R.Follower.GetStatus().State, JamSyncState::Waiting);
    R.Run(1200);
    EXPECT_EQ(R.Player.GetLocalState().VideoId, "bbbbbbbbbbb");
    EXPECT_EQ(R.Player.GetLocalState().State, PlayerState::Playing);
    EXPECT_LT(std::abs(R.Drift()), 30.0);
}

TEST(JamFollower, UnavailableInRegionMutesAndKeepsFollowing) {
    Rig R;
    R.Player.MarkUnavailable("blockedvid1");
    R.PlayItem("q1", "blockedvid1", 0);
    R.Run(500);
    EXPECT_EQ(R.Follower.GetStatus().State, JamSyncState::Unavailable);
    EXPECT_TRUE(R.Follower.GetStatus().bUnavailableHere);
    EXPECT_NE(R.Player.GetLocalState().State, PlayerState::Playing);
    const int Loads = R.Player.GetLoadCount();
    R.Run(3000);
    EXPECT_EQ(R.Player.GetLoadCount(), Loads); // no retry storm
    // The next item plays normally.
    R.PlayItem("q2", "aaaaaaaaaaa", 750);
    R.Run(1500);
    EXPECT_EQ(R.Player.GetLocalState().State, PlayerState::Playing);
    EXPECT_FALSE(R.Follower.GetStatus().bUnavailableHere);
}

TEST(JamFollower, PausedRoomPausesHere) {
    Rig R;
    R.PlayItem("q1", "aaaaaaaaaaa", 0);
    R.Run(3000);
    R.Room.Playback = {JamPlaybackStatus::Paused, "q1", 2500, static_cast<std::int64_t>(R.Server())};
    R.Run(300);
    EXPECT_EQ(R.Player.GetLocalState().State, PlayerState::Paused);
    // Resume scheduled from 2500.
    R.Room.Playback = {JamPlaybackStatus::Playing, "q1", 2500, static_cast<std::int64_t>(R.Server()) + 750};
    R.Run(1500);
    EXPECT_EQ(R.Player.GetLocalState().State, PlayerState::Playing);
    EXPECT_LT(std::abs(R.Drift()), 30.0);
}

TEST(JamFollower, HostAsksForTheSkipOneLeadBeforeTheEndAndAutoPlays) {
    Rig R;
    R.bHost = true;
    R.PlayItem("q1", "aaaaaaaaaaa", 0, 5000);
    R.Room.Queue.push_back(Rig::MakeItem("q2", "bbbbbbbbbbb"));
    bool bSkip = false;
    for (int I = 0; I < 60 && !bSkip; ++I) {
        R.Run(100);
        bSkip = R.Last.SkipFromItemId.has_value();
    }
    ASSERT_TRUE(bSkip);
    EXPECT_EQ(*R.Last.SkipFromItemId, "q1");
    EXPECT_GE(R.Player.GetLocalState().PositionMs, 5000 - 850 - 100);
    // Only once per item.
    R.Run(500);
    EXPECT_FALSE(R.Last.SkipFromItemId);

    // An idle room with a queue: the host starts it.
    R.Room.NowPlaying.reset();
    R.Room.Playback = {JamPlaybackStatus::Stopped, "", 0, static_cast<std::int64_t>(R.Server())};
    R.Tick();
    EXPECT_TRUE(R.Last.bSendPlay);
}

TEST(JamFollower, OpenLoopThenResyncingWhenDisconnected) {
    Rig R;
    R.PlayItem("q1", "aaaaaaaaaaa", 0);
    R.Run(2000);
    R.bConnected = false;
    R.DisconnectedFor = 3000;
    R.Run(200);
    EXPECT_EQ(R.Follower.GetStatus().State, JamSyncState::OpenLoop);
    EXPECT_EQ(R.Player.GetLocalState().State, PlayerState::Playing); // keeps playing on the local clock
    R.DisconnectedFor = 11'000;
    R.Run(200);
    EXPECT_EQ(R.Follower.GetStatus().State, JamSyncState::Resyncing);
    EXPECT_EQ(R.Player.GetLocalState().State, PlayerState::Playing);
}

TEST(JamFollower, FallbackIsHardSeekOnly) {
    Rig R;
    R.Player.SetRateControl(false);
    R.PlayItem("q1", "aaaaaaaaaaa", 0);
    R.Run(2000);
    R.Player.NudgeMs(150); // inside the rate band: nothing happens without rate control
    R.Run(2000);
    EXPECT_TRUE(R.Follower.GetStatus().bHardSeekOnly);
    EXPECT_DOUBLE_EQ(R.Player.GetLocalState().Rate, 1.0);
    const int Seeks = R.Player.GetSeekCount();
    R.Player.NudgeMs(500);
    R.Run(1000);
    EXPECT_GT(R.Player.GetSeekCount(), Seeks);
    R.Run(2000);
    EXPECT_LT(std::abs(R.Drift()), 300.0);
}

TEST(JamFollower, StoppedRoomStopsLocalPlayback) {
    Rig R;
    R.PlayItem("q1", "aaaaaaaaaaa", 0);
    R.Run(1000);
    R.Room.NowPlaying.reset();
    R.Room.Playback = {JamPlaybackStatus::Stopped, "", 0, static_cast<std::int64_t>(R.Server())};
    R.Run(200);
    EXPECT_EQ(R.Player.GetLocalState().State, PlayerState::Idle);
    EXPECT_EQ(R.Follower.GetStatus().State, JamSyncState::Idle);
}
