#include <gtest/gtest.h>

#include <cmath>
#include <limits>

#include "engine/Public/Audio/Crossfade.h"
#include "engine/Public/Playback/TrackTransition.h"
#include "engine/Public/Queue/QueueModel.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

// ADR-0247: how the next song is picked, when it is pre-loaded, and the fade's shape and length.

namespace {
    std::vector<Track> Songs(std::initializer_list<const char*> Ids) {
        std::vector<Track> Out;
        for (const char* Id : Ids) {
            Out.push_back(Track{.VideoId = Id, .Title = Id, .DurationSeconds = 200});
        }
        return Out;
    }

    std::string NextId(const QueueModel& Q) {
        const std::optional<QueueItem> Next = Q.PeekNext();
        return Next ? Next->Song.VideoId : "(none)";
    }
} // namespace

TEST(TrackTransition, EqualPowerCurveKeepsTheSummedPowerConstant) {
    const Crossfade::Gains Start = Crossfade::EqualPower(0.0);
    EXPECT_FLOAT_EQ(Start.Out, 1.0f);
    EXPECT_NEAR(Start.In, 0.0f, 1e-7f);
    const Crossfade::Gains End = Crossfade::EqualPower(1.0);
    EXPECT_NEAR(End.Out, 0.0f, 1e-7f);
    EXPECT_FLOAT_EQ(End.In, 1.0f);
    const Crossfade::Gains Mid = Crossfade::EqualPower(0.5);
    EXPECT_NEAR(Mid.Out, std::sqrt(0.5f), 1e-6f) << "-3 dB each at the midpoint, not -6 dB (a linear fade's dip)";
    EXPECT_NEAR(Mid.In, std::sqrt(0.5f), 1e-6f);
    float PreviousIn = -1.0f;
    for (int I = 0; I <= 100; ++I) {
        const Crossfade::Gains G = Crossfade::EqualPower(I / 100.0);
        EXPECT_NEAR(G.Out * G.Out + G.In * G.In, 1.0f, 1e-6f) << "at " << I << "%";
        EXPECT_GE(G.In, PreviousIn) << "the new track only ever gets louder";
        PreviousIn = G.In;
    }
    // Out of range or broken progress never produces a gain above 1 or a NaN.
    EXPECT_FLOAT_EQ(Crossfade::EqualPower(-3.0).Out, 1.0f);
    EXPECT_FLOAT_EQ(Crossfade::EqualPower(7.0).In, 1.0f);
    const Crossfade::Gains Nan = Crossfade::EqualPower(std::numeric_limits<double>::quiet_NaN());
    EXPECT_FLOAT_EQ(Nan.In, 1.0f);
    EXPECT_TRUE(std::isfinite(Nan.Out));
}

TEST(TrackTransition, TheFadeIsAtMostHalfOfTheShorterTrack) {
    constexpr std::uint64_t Rate = 44100;
    // 6 s requested between two 3-minute songs: 6 s.
    EXPECT_EQ(Crossfade::EffectiveFrames(6 * Rate, 180 * Rate, 200 * Rate), 6 * Rate);
    // A 4 s jingle next: 2 s at most, so it is never mostly overlap.
    EXPECT_EQ(Crossfade::EffectiveFrames(6 * Rate, 180 * Rate, 4 * Rate), 2 * Rate);
    // A 5 s current track: 2.5 s.
    EXPECT_EQ(Crossfade::EffectiveFrames(12 * Rate, 5 * Rate, 200 * Rate), 5 * Rate / 2);
    // Unknown next length: only the current one limits it.
    EXPECT_EQ(Crossfade::EffectiveFrames(6 * Rate, 180 * Rate, 0), 6 * Rate);
    // Off, or an unknown current length: no fade (a gapless hand-over).
    EXPECT_EQ(Crossfade::EffectiveFrames(0, 180 * Rate, 200 * Rate), 0u);
    EXPECT_EQ(Crossfade::EffectiveFrames(6 * Rate, 0, 200 * Rate), 0u);
    EXPECT_EQ(Crossfade::EffectiveFrames(6 * Rate, 1, 1), 0u) << "a one-frame track can't fade";
}

TEST(TrackTransition, PlanCoversEveryReasonNotToPreload) {
    const TransitionInputs Ready{.bGapless = true,
                                 .Crossfade = 0ms,
                                 .bAutoAdvance = true,
                                 .bActiveSupportsTransitions = true,
                                 .bHasNext = true,
                                 .bNextCached = false,
                                 .bOnline = true,
                                 .bNativeChoice = true,
                                 .Position = 190s,
                                 .Duration = 200s};
    EXPECT_EQ(PlanTransition(Ready), TransitionPlan::Preload);

    TransitionInputs In = Ready;
    In.bGapless = false;
    EXPECT_EQ(PlanTransition(In), TransitionPlan::Disabled) << "gapless off and crossfade 0";
    In.Crossfade = 3s;
    EXPECT_EQ(PlanTransition(In), TransitionPlan::Preload) << "crossfade works without the gapless switch";

    In = Ready;
    In.bAutoAdvance = false;
    EXPECT_EQ(PlanTransition(In), TransitionPlan::JamActive);
    In = Ready;
    In.bActiveSupportsTransitions = false;
    EXPECT_EQ(PlanTransition(In), TransitionPlan::NotNative);
    In = Ready;
    In.bHasNext = false;
    EXPECT_EQ(PlanTransition(In), TransitionPlan::NothingNext);
    In = Ready;
    In.bOnline = false;
    EXPECT_EQ(PlanTransition(In), TransitionPlan::NextNotNative) << "offline and not downloaded: it would be skipped";
    In.bNextCached = true;
    EXPECT_EQ(PlanTransition(In), TransitionPlan::Preload) << "a downloaded track plays offline";
    In = Ready;
    In.bNativeChoice = false;
    EXPECT_EQ(PlanTransition(In), TransitionPlan::NextNotNative) << "it would stream on the fallback";
    In.bNextCached = true;
    EXPECT_EQ(PlanTransition(In), TransitionPlan::Preload) << "the cache always plays natively";
    In = Ready;
    In.Duration = 0ms;
    EXPECT_EQ(PlanTransition(In), TransitionPlan::UnknownDuration);
}

TEST(TrackTransition, PreloadStartsFifteenSecondsPlusTheFadeBeforeTheEnd) {
    TransitionInputs In{.bActiveSupportsTransitions = true, .bHasNext = true, .Duration = 200s};
    In.Position = 184'999ms;
    EXPECT_EQ(PlanTransition(In), TransitionPlan::TooEarly);
    In.Position = 185s;
    EXPECT_EQ(PlanTransition(In), TransitionPlan::Preload);
    In.Crossfade = 12s;
    In.Position = 172'999ms;
    EXPECT_EQ(PlanTransition(In), TransitionPlan::TooEarly);
    In.Position = 173s;
    EXPECT_EQ(PlanTransition(In), TransitionPlan::Preload);
    // A track shorter than the lead pre-loads its successor as soon as it starts.
    In.Duration = 10s;
    In.Position = 0ms;
    EXPECT_EQ(PlanTransition(In), TransitionPlan::Preload);
    EXPECT_EQ(PreloadLead(6s), 21s);
}

TEST(TrackTransition, NextSongFollowsRepeatShuffleAndTheEndOfTheQueue) {
    QueueModel Q;
    Q.SetQueue(Songs({"a", "b", "c"}), 0, {});
    EXPECT_EQ(NextId(Q), "b");
    Q.JumpTo(2);
    EXPECT_EQ(NextId(Q), "(none)") << "repeat off: nothing after the last song";
    Q.SetRepeat(RepeatMode::All);
    EXPECT_EQ(NextId(Q), "a") << "repeat all wraps to the first";
    Q.SetRepeat(RepeatMode::One);
    EXPECT_EQ(NextId(Q), "c") << "repeat one: the same song again";
    Q.SetRepeat(RepeatMode::Off);

    // "Play next" goes first; "add to queue" last.
    Q.JumpTo(0);
    Q.AddToQueue(Songs({"z"}));
    Q.PlayNext(Songs({"n"}));
    EXPECT_EQ(NextId(Q), "n");

    // Shuffle reorders the items themselves: the next song is the one after the current in that order.
    QueueModel S;
    S.SeedForTests(7);
    S.SetQueue(Songs({"a", "b", "c", "d", "e", "f"}), 2, {});
    S.SetShuffle(true);
    const std::vector<QueueItem> Items = S.GetItems();
    ASSERT_EQ(S.GetCurrent()->Song.VideoId, "c");
    EXPECT_EQ(NextId(S), Items[1].Song.VideoId);
    // Whatever PeekNext says is exactly where Next() goes.
    for (int I = 0; I < 5; ++I) {
        const std::string Peeked = NextId(S);
        ASSERT_EQ(S.Next()->Song.VideoId, Peeked);
    }
    EXPECT_EQ(NextId(S), "(none)");
}

TEST(TrackTransition, AdvanceToFollowsTheAudibleTrackThroughQueueEdits) {
    QueueModel Q;
    Q.SetQueue(Songs({"a", "b", "c", "d"}), 0, {});
    const std::uint64_t B = Q.PeekNext()->ItemId;
    const std::uint64_t Before = Q.GetRevision();
    ASSERT_TRUE(Q.AdvanceTo(B));
    EXPECT_EQ(Q.GetCurrent()->Song.VideoId, "b") << "the plain case is Next()";
    EXPECT_GT(Q.GetRevision(), Before);

    // d was queued; then the user dragged it to the front of the upcoming songs: still found.
    const std::uint64_t D = Q.GetItems()[3].ItemId;
    ASSERT_TRUE(Q.Move(3, 2));
    ASSERT_TRUE(Q.AdvanceTo(D));
    EXPECT_EQ(Q.GetCurrent()->Song.VideoId, "d");

    // Moved behind the current song (or anywhere): the queue jumps to it.
    const std::uint64_t A = Q.GetItems()[0].ItemId;
    ASSERT_TRUE(Q.AdvanceTo(A));
    EXPECT_EQ(Q.GetCurrent()->Song.VideoId, "a");

    // Removed: nothing, and the queue stays where it was.
    const std::uint64_t C = Q.GetItems()[3].ItemId;
    ASSERT_EQ(Q.GetItems()[3].Song.VideoId, "c");
    ASSERT_TRUE(Q.Remove(3));
    const std::uint64_t Revision = Q.GetRevision();
    EXPECT_FALSE(Q.AdvanceTo(C));
    EXPECT_EQ(Q.GetCurrent()->Song.VideoId, "a");
    EXPECT_EQ(Q.GetRevision(), Revision);

    // Repeat one: the same item.
    Q.SetRepeat(RepeatMode::One);
    ASSERT_TRUE(Q.AdvanceTo(Q.PeekNext()->ItemId));
    EXPECT_EQ(Q.GetCurrent()->Song.VideoId, "a");
}
