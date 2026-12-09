#include <gtest/gtest.h>

#include <cmath>

#include "engine/Public/Jam/ClockSync.h"
#include "engine/Public/Jam/DriftController.h"
#include "engine/Public/Jam/SeqTracker.h"

using namespace unsignedhx;

// --- ClockSync ---

TEST(ClockSync, OffsetComesFromTheMinimumRttSample) {
    ClockSync C;
    // True offset 5000 ms. Samples with asymmetric delays: error <= RTT/2.
    EXPECT_TRUE(C.AddSample(0, 100, 5000 + 80));  // server stamped late (asymmetric): offset 5030
    EXPECT_TRUE(C.AddSample(200, 210, 5000 + 205)); // RTT 10, symmetric: offset 5000
    EXPECT_TRUE(C.AddSample(300, 380, 5000 + 310)); // RTT 80
    EXPECT_DOUBLE_EQ(C.GetBestRttMs(), 10.0);
    EXPECT_DOUBLE_EQ(C.GetTargetOffset(), 5000.0);
    EXPECT_NEAR(C.ServerNow(1000), 6000.0, 30.0); // first sample applied directly, then a small move jumps
}

TEST(ClockSync, RejectsNegativeAndSlowSamples) {
    ClockSync C;
    EXPECT_FALSE(C.AddSample(100, 50, 1));
    EXPECT_FALSE(C.AddSample(0, 1500, 1));
    EXPECT_FALSE(C.HasOffset());
    EXPECT_TRUE(C.AddSample(0, 20, 1010));
    EXPECT_TRUE(C.HasOffset());
    EXPECT_DOUBLE_EQ(C.OffsetAt(20), 1000.0);
}

TEST(ClockSync, KeepsTheLast16Samples) {
    ClockSync C;
    C.AddSample(0, 2, 101); // RTT 2, offset 100
    for (int I = 1; I <= 16; ++I) {
        C.AddSample(I * 1000.0, I * 1000.0 + 50, I * 1000.0 + 25 + 100);
    }
    EXPECT_EQ(C.GetSampleCount(), 16u);
    EXPECT_DOUBLE_EQ(C.GetBestRttMs(), 50.0); // the RTT-2 sample fell out of the window
}

TEST(ClockSync, LargeOffsetMovesSlewInsteadOfJumping) {
    ClockSync C;
    C.AddSample(0, 10, 1005); // offset 1000
    EXPECT_DOUBLE_EQ(C.OffsetAt(10), 1000.0);
    // A much better sample says 1100: a move of 100 ms slews at 1 ms per 100 ms.
    C.AddSample(1000, 1002, 2101); // RTT 2, offset 1100
    EXPECT_DOUBLE_EQ(C.GetTargetOffset(), 1100.0);
    EXPECT_NEAR(C.OffsetAt(1002), 1000.0, 0.01);
    EXPECT_NEAR(C.OffsetAt(2002), 1010.0, 0.01);  // +10 ms after 1 s
    EXPECT_NEAR(C.OffsetAt(11002), 1100.0, 0.01); // done after 10 s
    EXPECT_NEAR(C.OffsetAt(20000), 1100.0, 0.01);
    // A small move (<= 20 ms) applies at once.
    C.AddSample(20000, 20001, 21115.5); // RTT 1, offset 1115
    EXPECT_NEAR(C.OffsetAt(20001), 1115.0, 0.01);
}

// --- SeqTracker ---

TEST(SeqTracker, BaselineThenGapTriggersOneResync) {
    SeqTracker T;
    EXPECT_EQ(T.OnFrame(JamSeqKind::Private, 0), SeqTracker::Verdict::Apply); // challenge before the snapshot
    EXPECT_EQ(T.OnFrame(JamSeqKind::State, 3), SeqTracker::Verdict::Drop);    // covered by the snapshot
    T.OnSnapshot(5);
    EXPECT_EQ(T.OnFrame(JamSeqKind::State, 6), SeqTracker::Verdict::Apply);
    EXPECT_EQ(T.OnFrame(JamSeqKind::Volatile, 6), SeqTracker::Verdict::Apply); // playhead carries the current seq
    EXPECT_EQ(T.OnFrame(JamSeqKind::Private, 6), SeqTracker::Verdict::Apply);
    EXPECT_EQ(T.OnFrame(JamSeqKind::State, 6), SeqTracker::Verdict::Drop);    // duplicate
    EXPECT_EQ(T.OnFrame(JamSeqKind::State, 8), SeqTracker::Verdict::Gap);     // 7 was missed
    EXPECT_TRUE(T.IsAwaitingSnapshot());
    EXPECT_EQ(T.OnFrame(JamSeqKind::State, 9), SeqTracker::Verdict::Drop);    // resync pending: once only
    T.OnSnapshot(9);
    EXPECT_FALSE(T.IsAwaitingSnapshot());
    EXPECT_EQ(T.OnFrame(JamSeqKind::State, 10), SeqTracker::Verdict::Apply);
}

TEST(SeqTracker, VolatileOrPrivateAheadOfLastIsAGap) {
    SeqTracker T;
    T.OnSnapshot(2);
    EXPECT_EQ(T.OnFrame(JamSeqKind::Volatile, 3), SeqTracker::Verdict::Gap);
    T.OnSnapshot(3);
    EXPECT_EQ(T.OnFrame(JamSeqKind::Private, 4), SeqTracker::Verdict::Gap);
    T.Reset();
    EXPECT_FALSE(T.HasBaseline());
}

// --- DriftController ---

TEST(DriftController, DeadbandHysteresisAndRateDirection) {
    DriftController D;
    double Rate = 1.0;
    double T = 0;
    // 30 ms: inside the deadband.
    for (int I = 0; I < 5; ++I) {
        const DriftDecision R = D.Update(30, 1000, T += 100, Rate);
        EXPECT_EQ(R.Action, DriftDecision::Kind::None);
        EXPECT_EQ(R.State, DriftState::InSync);
    }
    // 120 ms ahead: slow down, clamped to -2%.
    DriftDecision R;
    for (int I = 0; I < 5; ++I) {
        R = D.Update(120, 1000, T += 100, Rate);
        if (R.Action == DriftDecision::Kind::SetRate) {
            Rate = R.Rate;
        }
    }
    EXPECT_EQ(R.State, DriftState::Correcting);
    EXPECT_NEAR(Rate, 0.98, 1e-9);
    // 30 ms: still correcting (exit is 20 ms), with a proportional rate.
    for (int I = 0; I < 5; ++I) {
        R = D.Update(30, 1000, T += 100, Rate);
        if (R.Action == DriftDecision::Kind::SetRate) {
            Rate = R.Rate;
        }
    }
    EXPECT_EQ(R.State, DriftState::Correcting);
    EXPECT_NEAR(Rate, 1.0 - 30.0 / 1500.0, 1e-9);
    // Under 20 ms: back to 1.0.
    for (int I = 0; I < 5; ++I) {
        R = D.Update(10, 1000, T += 100, Rate);
        if (R.Action == DriftDecision::Kind::SetRate) {
            Rate = R.Rate;
        }
    }
    EXPECT_EQ(R.State, DriftState::InSync);
    EXPECT_DOUBLE_EQ(Rate, 1.0);
    // Behind: speed up.
    for (int I = 0; I < 5; ++I) {
        R = D.Update(-200, 1000, T += 100, Rate);
        if (R.Action == DriftDecision::Kind::SetRate) {
            Rate = R.Rate;
        }
    }
    EXPECT_NEAR(Rate, 1.02, 1e-9);
}

TEST(DriftController, HardSeekNeedsTwoSamplesThenSettlesAndLearnsTheLead) {
    DriftController D;
    // One outlier doesn't seek (median with the in-sync samples).
    D.Update(0, 1000, 0, 1.0);
    D.Update(0, 1000, 100, 1.0);
    EXPECT_EQ(D.Update(900, 1000, 200, 1.0).Action, DriftDecision::Kind::None);
    D.Reset();
    EXPECT_NE(D.Update(-500, 10'000, 300, 1.0).Action, DriftDecision::Kind::Seek);
    const DriftDecision Seek = D.Update(-500, 10'100, 400, 1.0);
    ASSERT_EQ(Seek.Action, DriftDecision::Kind::Seek);
    EXPECT_EQ(Seek.SeekToMs, 10'100);
    EXPECT_EQ(Seek.State, DriftState::Seeking);
    // Measurements during the settle time are ignored.
    EXPECT_EQ(D.Update(-120, 0, 800, 1.0).Action, DriftDecision::Kind::None);
    // After it, the residual (-80 ms: the seek took 80 ms) moves the lead by half.
    D.Update(-80, 20'000, 1700, 1.0);
    EXPECT_NEAR(D.GetSeekLeadMs(), 40.0, 1e-9);
    D.Reset();
    D.Update(-400, 30'000, 2000, 1.0);
    EXPECT_EQ(D.Update(-400, 30'000, 2100, 1.0).SeekToMs, 30'040);
}

TEST(DriftController, OneStaleSampleNeverHardSeeksEvenWhenItPullsTheMeanPastTheLimit) {
    // ADR-0235: the median of an even count is the mean of the middle pair, so a fresh window
    // holding one in-sync sample and one stale pulse (0 and 700 ms: mean 350 > 300) used to seek.
    DriftController D;
    D.Update(0, 1000, 0, 1.0);
    EXPECT_NE(D.Update(700, 1000, 100, 1.0).Action, DriftDecision::Kind::Seek) << "only one of two samples is past the limit";
    D.Reset();
    D.Update(-100, 1000, 200, 1.0);
    EXPECT_NE(D.Update(-650, 1000, 300, 1.0).Action, DriftDecision::Kind::Seek) << "same when behind";
    // Four samples, two in sync and two past the limit: the middle pair disagrees, so wait for one more.
    D.Reset();
    D.Update(0, 1000, 400, 1.0);
    D.Update(0, 1000, 500, 1.0);
    D.Update(700, 1000, 600, 1.0);
    EXPECT_NE(D.Update(700, 1000, 700, 1.0).Action, DriftDecision::Kind::Seek);
    // The fifth sample makes the majority: now it seeks.
    EXPECT_EQ(D.Update(700, 1000, 800, 1.0).Action, DriftDecision::Kind::Seek);
    // Two samples that are both past the limit still seek at once.
    DriftController Fresh;
    Fresh.Update(350, 1000, 0, 1.0);
    EXPECT_EQ(Fresh.Update(900, 1000, 100, 1.0).Action, DriftDecision::Kind::Seek);
}

TEST(DriftController, HardSeekOnlyModeNeverChangesRate) {
    DriftConfig Config;
    Config.bHardSeekOnly = true;
    DriftController D(Config);
    for (int I = 0; I < 6; ++I) {
        const DriftDecision R = D.Update(150, 1000, I * 100.0, 1.0);
        EXPECT_EQ(R.Action, DriftDecision::Kind::None);
    }
    // A stale rate from before the switch is reset to 1.0.
    EXPECT_EQ(D.Update(150, 1000, 700, 1.01).Action, DriftDecision::Kind::SetRate);
    D.Reset();
    D.Update(400, 1000, 800, 1.0);
    EXPECT_EQ(D.Update(400, 1000, 900, 1.0).Action, DriftDecision::Kind::Seek);
}

TEST(DriftController, SimulatedGuestConvergesWithRateControl) {
    // A guest 150 ms ahead of the host at a 10 Hz tick: the ±2% rate removes up to 20 ms/s.
    DriftController D;
    double Drift = 150.0;
    double Rate = 1.0;
    double SecondsToDeadband = -1;
    for (int Tick = 0; Tick < 300; ++Tick) {
        const double Now = Tick * 100.0;
        Drift += (Rate - 1.0) * 100.0; // media time gained/lost this tick
        const DriftDecision R = D.Update(Drift, 1000, Now, Rate);
        if (R.Action == DriftDecision::Kind::SetRate) {
            Rate = R.Rate;
        }
        ASSERT_NE(R.Action, DriftDecision::Kind::Seek);
        if (SecondsToDeadband < 0 && std::abs(Drift) < 50.0) {
            SecondsToDeadband = Now / 1000.0;
        }
    }
    EXPECT_GT(SecondsToDeadband, 0.0);
    EXPECT_LT(SecondsToDeadband, 6.0); // 100 ms at 2% takes 5 s, plus the median's lag
    EXPECT_LT(std::abs(Drift), 20.0);
    EXPECT_DOUBLE_EQ(Rate, 1.0);
}

TEST(DriftController, SmallDriftClosesInAboutTwoAndAHalfSeconds) {
    DriftController D;
    double Drift = -60.0;
    double Rate = 1.0;
    double Done = -1;
    for (int Tick = 0; Tick < 100; ++Tick) {
        Drift += (Rate - 1.0) * 100.0;
        const DriftDecision R = D.Update(Drift, 1000, Tick * 100.0, Rate);
        if (R.Action == DriftDecision::Kind::SetRate) {
            Rate = R.Rate;
        }
        if (Done < 0 && R.State == DriftState::InSync && Tick > 2) {
            Done = Tick / 10.0;
        }
    }
    EXPECT_GT(Done, 1.0);
    EXPECT_LT(Done, 4.5);
}
