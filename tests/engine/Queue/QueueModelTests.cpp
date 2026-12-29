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

TEST(QueueModel, ExtendContextAddsLaterBatchesOfTheSamePlaylistOnly) {
    QueueModel Q;
    const QueueContext Context{.Type = QueueContext::Kind::Playlist, .Id = "PL1", .Title = "Long"};
    Q.SetQueue(Tracks({"a", "b"}), 0, Context);
    Q.AddToQueue(Tracks({"u"})); // the user's own addition stays after the playlist
    EXPECT_TRUE(Q.ExtendContext(QueueContext::Kind::Playlist, "PL1", Tracks({"c", "d"})));
    EXPECT_EQ(Order(Q), (std::vector<std::string>{"a", "b", "c", "d", "u"}));
    EXPECT_EQ(Q.GetItems()[2].Source, "context");
    EXPECT_FALSE(Q.GetItems()[2].bUserAdded);
    // Another playlist (or an album with the same id) is not extended.
    EXPECT_FALSE(Q.ExtendContext(QueueContext::Kind::Playlist, "PL2", Tracks({"x"})));
    EXPECT_FALSE(Q.ExtendContext(QueueContext::Kind::Album, "PL1", Tracks({"x"})));
    EXPECT_EQ(Q.GetItems().size(), 5u);
}

TEST(QueueModel, ExtendContextWhileShuffledScattersAndUnshufflesInOrder) {
    QueueModel Q;
    Q.SeedForTests(7);
    Q.SetQueue(Tracks({"a", "b", "c"}), 1, {.Type = QueueContext::Kind::Playlist, .Id = "PL1"});
    Q.SetShuffle(true);
    const std::string Playing = Q.GetCurrent()->Song.VideoId;
    std::vector<Track> More;
    for (int I = 0; I < 20; ++I) {
        More.push_back(Tracks({"m"}).front());
        More.back().VideoId = "m" + std::to_string(I);
    }
    EXPECT_TRUE(Q.ExtendContext(QueueContext::Kind::Playlist, "PL1", More));
    EXPECT_EQ(Q.GetItems().size(), 23u);
    EXPECT_EQ(Q.GetCurrent()->Song.VideoId, Playing); // the playing track never moves
    EXPECT_EQ(Q.GetCurrentIndex(), 0u);
    Q.SetShuffle(false);
    std::vector<std::string> Expected{"a", "b", "c"};
    for (int I = 0; I < 20; ++I) { Expected.push_back("m" + std::to_string(I)); }
    EXPECT_EQ(Order(Q), Expected);
    EXPECT_EQ(Q.GetCurrent()->Song.VideoId, Playing);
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

// Review batch 4: "play next" while shuffled was remembered at the end of the original order, so
// turning shuffle off moved the song from "next" to the end of the queue.
TEST(QueueModel, PlayNextWhileShuffledStillPlaysNextAfterUnshuffle) {
    QueueModel Q;
    Q.SeedForTests(7);
    Q.SetQueue(Tracks({"a", "b", "c", "d", "e", "f"}), 2, {});
    Q.SetShuffle(true);
    Q.PlayNext(Tracks({"x"}));
    Q.PlayNext(Tracks({"y"}));
    EXPECT_EQ(Q.PeekNext()->Song.VideoId, "x");
    Q.SetShuffle(false);
    EXPECT_EQ(Order(Q), (std::vector<std::string>{"a", "b", "c", "x", "y", "d", "e", "f"}));
    EXPECT_EQ(Q.GetCurrent()->Song.VideoId, "c");
    EXPECT_EQ(Q.Next()->Song.VideoId, "x");
    EXPECT_EQ(Q.Next()->Song.VideoId, "y");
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
    ASSERT_TRUE(Restored.FromJson(Saved));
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
    EXPECT_FALSE(Garbage.FromJson(nlohmann::json::parse(R"({"version":99})")));
    EXPECT_FALSE(Garbage.GetCurrent().has_value());

    // Round trip through text too (parsed numbers come back unsigned/signed differently).
    QueueModel FromText;
    EXPECT_TRUE(FromText.FromJson(nlohmann::json::parse(Saved.dump())));
    EXPECT_EQ(Order(FromText), Order(Q));
}

TEST(QueueModel, HostileShapesAreRejectedWithoutThrowing) {
    // Each of these made nlohmann's value()/get() throw type_error before M6, killing startup.
    const char* Hostile[] = {
        R"("just a string")",
        R"([1,2,3])",
        R"({"version":"1","items":[]})",
        R"({"version":1,"items":"not an array"})",
        R"({"version":1,"items":["row is a string"]})",
        R"({"version":1,"items":[{"track":"string track"}]})",
        R"({"version":1,"items":[{"track":{"video_id":42}}]})",
        R"({"version":1,"items":[{"track":{"video_id":"a","title":["x"]}}]})",
        R"({"version":1,"items":[{"track":{"video_id":"a","duration_seconds":"3:30"}}]})",
        R"({"version":1,"items":[{"track":{"video_id":"a","artists":"Someone"}}]})",
        R"({"version":1,"items":[{"track":{"video_id":"a","artists":["Someone"]}}]})",
        R"({"version":1,"items":[{"track":{"video_id":"a","artists":[{"name":7}]}}]})",
        R"({"version":1,"items":[{"track":{"video_id":"a","album":"Album"}}]})",
        R"({"version":1,"items":[{"track":{"video_id":"a","feedback_tokens":[]}}]})",
        R"({"version":1,"items":[{"track":{"video_id":"a","explicit":"yes"}}]})",
        R"({"version":1,"items":[{"track":{"video_id":"a"},"id":-1}]})",
        R"({"version":1,"items":[{"track":{"video_id":"a"},"user":"true"}]})",
        R"({"version":1,"items":[{"track":{"video_id":"a"},"source":{}}]})",
        R"({"version":1,"items":[],"current":"0"})",
        R"({"version":1,"items":[],"current":-5})",
        R"({"version":1,"items":[],"context":"radio"})",
        R"({"version":1,"items":[],"context":{"type":"Playlist"}})",
        R"({"version":1,"items":[],"context":{"title":null}})",
        R"({"version":1,"items":[],"shuffled":1})",
        R"({"version":1,"items":[],"repeat":"All"})",
        R"({"version":1,"items":[],"original_order":"1,2"})",
        R"({"version":1,"items":[],"original_order":[1,"2"]})",
    };
    for (const char* Text : Hostile) {
        QueueModel Q;
        Q.SetQueue(Tracks({"pre"}), 0, {});
        Result<void> Loaded = Q.FromJson(nlohmann::json::parse(Text));
        EXPECT_FALSE(Loaded) << Text;
        EXPECT_TRUE(Q.GetItems().empty()) << "starts empty: " << Text;
    }
}

// "Start radio" plays the song's radio watch playlist; without it YouTube answers with the song
// alone and the queue stopped after one track (2026-11-28).
TEST(QueueRadio, RadioPlaylistIsRdamvmPlusTheVideoId) {
    EXPECT_EQ(RadioPlaylistFor("dQw4w9WgXcQ"), "RDAMVMdQw4w9WgXcQ");
    EXPECT_EQ(RadioPlaylistFor("a-b_c123XYZ"), "RDAMVMa-b_c123XYZ");
    EXPECT_EQ(RadioPlaylistFor(""), "");
    EXPECT_EQ(RadioPlaylistFor("short"), "");
    EXPECT_EQ(RadioPlaylistFor("dQw4w9WgXcQx"), "");
    EXPECT_EQ(RadioPlaylistFor("dQw4w9WgX/Q"), "");
}
