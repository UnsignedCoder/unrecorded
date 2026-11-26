#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include "engine/Public/Queue/QueueModel.h"

using namespace unsignedhx;

namespace {
    std::vector<Track> Tracks(std::initializer_list<const char*> Ids) {
        std::vector<Track> Out;
        for (const char* Id : Ids) {
            Track T;
            T.VideoId = Id;
            T.Title = std::string("Title ") + Id;
            Out.push_back(T);
        }
        return Out;
    }
    std::vector<std::string> Order(const QueueModel& Q) {
        std::vector<std::string> Out;
        for (const auto& I : Q.GetItems()) { Out.push_back(I.Song.VideoId); }
        return Out;
    }
} // namespace

TEST(QueueModel, PlayNextKeepsOrderAndAddToQueueAppends) {
    QueueModel Q;
    Q.SetQueue(Tracks({"a", "b", "c"}), 0, {});
    Q.PlayNext(Tracks({"x"}));
    Q.PlayNext(Tracks({"y"})); // after x, not before it
    Q.AddToQueue(Tracks({"z"}));
    EXPECT_EQ(Order(Q), (std::vector<std::string>{"a", "x", "y", "b", "c", "z"}));
    EXPECT_EQ(Q.Next()->Song.VideoId, "x");
    EXPECT_EQ(Q.Next()->Song.VideoId, "y");
}

TEST(QueueModel, RepeatModesAndEnd) {
    QueueModel Q;
    Q.SetQueue(Tracks({"a", "b"}), 1, {});
    EXPECT_FALSE(Q.Next().has_value()) << "repeat off: end of queue";
    Q.SetRepeat(RepeatMode::All);
    EXPECT_EQ(Q.PeekNext()->Song.VideoId, "a");
    EXPECT_EQ(Q.Next()->Song.VideoId, "a") << "wraps";
    Q.SetRepeat(RepeatMode::One);
    EXPECT_EQ(Q.Next()->Song.VideoId, "a") << "repeat one stays";
    Q.SetRepeat(RepeatMode::All);
    EXPECT_EQ(Q.Previous()->Song.VideoId, "b") << "previous wraps with repeat all";
}

TEST(QueueModel, ShuffleKeepsCurrentFirstAndUnshuffleRestoresOrder) {
    QueueModel Q;
    Q.SeedForTests(7);
    Q.SetQueue(Tracks({"a", "b", "c", "d", "e", "f"}), 2, {});
    Q.SetShuffle(true);
    EXPECT_EQ(Q.GetCurrent()->Song.VideoId, "c");
    EXPECT_EQ(Q.GetCurrentIndex(), 0u);
    EXPECT_NE(Order(Q), (std::vector<std::string>{"c", "a", "b", "d", "e", "f"})) << "seed 7 must actually permute";
    Q.Next(); // move on inside the shuffled order
    const std::string Playing = Q.GetCurrent()->Song.VideoId;
    Q.SetShuffle(false);
    EXPECT_EQ(Order(Q), (std::vector<std::string>{"a", "b", "c", "d", "e", "f"}));
    EXPECT_EQ(Q.GetCurrent()->Song.VideoId, Playing) << "current track stays current";
}

TEST(QueueModel, MoveRemoveJumpTrackCurrentAndRevisionBumps) {
    QueueModel Q;
    Q.SetQueue(Tracks({"a", "b", "c", "d"}), 1, {});
    const auto R0 = Q.GetRevision();
    ASSERT_TRUE(Q.Move(3, 0));
    EXPECT_EQ(Order(Q), (std::vector<std::string>{"d", "a", "b", "c"}));
    EXPECT_EQ(Q.GetCurrent()->Song.VideoId, "b") << "current follows its item";
    ASSERT_TRUE(Q.Remove(0));
    EXPECT_EQ(Q.GetCurrent()->Song.VideoId, "b");
    EXPECT_FALSE(Q.Remove(99));
    ASSERT_TRUE(Q.JumpTo(2));
    EXPECT_EQ(Q.GetCurrent()->Song.VideoId, "c");
    EXPECT_GT(Q.GetRevision(), R0);
    Q.ClearUpcoming();
    EXPECT_EQ(Order(Q), (std::vector<std::string>{"c"}));
}

TEST(QueueModel, NeedsMoreOnlyForRadioContexts) {
    QueueModel Q;
    Q.SetQueue(Tracks({"a", "b"}), 0, {QueueContext::Kind::Radio, "", "Radio", "RDAMVMa"});
    EXPECT_TRUE(Q.NeedsMore());
    Q.AppendRadio(Tracks({"c", "d", "e", "f"}));
    EXPECT_FALSE(Q.NeedsMore());
    QueueModel Album;
    Album.SetQueue(Tracks({"a"}), 0, {QueueContext::Kind::Album, "MPREb", "LP", ""});
    EXPECT_FALSE(Album.NeedsMore()) << "albums end; no autoplay without a radio id";
}

TEST(QueueModel, PersistsAcrossRestartsIncludingShuffleState) {
    QueueModel Q;
    Q.SeedForTests(3);
    Q.SetQueue(Tracks({"a", "b", "c", "d"}), 1, {QueueContext::Kind::Playlist, "PL1", "Mix", "RDCLAK"});
    Q.PlayNext(Tracks({"x"}), "ai:claude-desktop");
    Q.SetShuffle(true);
    Q.SetRepeat(RepeatMode::All);
    const nlohmann::json Saved = Q.ToJson();

    QueueModel Restored;
    Restored.FromJson(Saved);
    EXPECT_EQ(Order(Restored), Order(Q));
    EXPECT_EQ(Restored.GetCurrent()->Song.VideoId, Q.GetCurrent()->Song.VideoId);
    EXPECT_TRUE(Restored.IsShuffled());
    EXPECT_EQ(Restored.GetRepeat(), RepeatMode::All);
    EXPECT_EQ(Restored.GetContext().Title, "Mix");
    Restored.SetShuffle(false);
    EXPECT_EQ(Order(Restored), (std::vector<std::string>{"a", "b", "x", "c", "d"}));
    // New items after restore get fresh, non-colliding ids.
    Restored.AddToQueue(Tracks({"n"}));
    std::set<std::uint64_t> Ids;
    for (const auto& I : Restored.GetItems()) { EXPECT_TRUE(Ids.insert(I.ItemId).second); }

    QueueModel Garbage;
    Garbage.FromJson(nlohmann::json::parse(R"({"version":99})"));
    EXPECT_FALSE(Garbage.GetCurrent().has_value());
}
