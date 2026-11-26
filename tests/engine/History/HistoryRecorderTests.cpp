#include <gtest/gtest.h>

#include <fstream>

#include <sqlite3.h>

#include "engine/Public/History/HistoryRecorder.h"

using namespace unsignedhx;

namespace {
    std::filesystem::path FreshDb(const char* Name) {
        const auto Dir = std::filesystem::temp_directory_path() / "ytm-history-tests" / Name;
        std::filesystem::remove_all(Dir);
        std::filesystem::create_directories(Dir);
        return Dir / "listening.db";
    }

    Track Song(const char* Id, int Seconds = 213) {
        Track T;
        T.VideoId = Id;
        T.Title = std::string("Song ") + Id;
        T.DurationSeconds = Seconds;
        T.Artists = {{"UCartistA", "Artist A"}, {"", "Unlinked B"}};
        T.Album = {"MPREb_x", "Album"};
        return T;
    }

    std::int64_t Now() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }
} // namespace

TEST(HistoryRecorder, ClassifiesCompletedSkippedSampledAndCountsReplaysSeparately) {
    auto Rec = HistoryRecorder::Open(FreshDb("classify"), "test");
    ASSERT_TRUE(Rec) << Rec.error().ToString();
    auto& R = **Rec;

    R.OnInstanceStarted("i1", Song("aaaaaaaaaa1"), {});
    R.OnProgress("i1", 180'000); // 180/213 s = 84% -> completed even though skipped late
    R.OnEnded("i1", PlayEndReason::Skipped);

    R.OnInstanceStarted("i2", Song("aaaaaaaaaa2"), {});
    R.OnProgress("i2", 10'000);
    R.OnEnded("i2", PlayEndReason::Skipped); // early skip -> skipped + sampled

    R.OnInstanceStarted("i3", Song("aaaaaaaaaa2"), {}); // replay of the same song = new instance
    R.OnProgress("i3", 60'000);
    R.OnEnded("i3", PlayEndReason::Skipped); // skipped, but > 30 s -> not sampled

    R.OnInstanceStarted("i4", Song("aaaaaaaaaa3", 40), {}); // short track: sample threshold is 50% = 20 s
    R.OnProgress("i4", 25'000);
    R.OnEnded("i4", PlayEndReason::Stopped);
    R.Flush();

    const auto Plays = R.GetRecentPlays(10);
    ASSERT_EQ(Plays.size(), 4u);
    std::map<std::string, PlayRecord> ById;
    for (const auto& P : Plays) { ById[P.InstanceId] = P; }
    EXPECT_TRUE(ById["i1"].bCompleted);
    EXPECT_FALSE(ById["i1"].bSkipped) << "completed wins over a late skip";
    EXPECT_TRUE(ById["i2"].bSkipped && ById["i2"].bSampled);
    EXPECT_TRUE(ById["i3"].bSkipped);
    EXPECT_FALSE(ById["i3"].bSampled);
    EXPECT_FALSE(ById["i4"].bSampled) << "25 s of a 40 s track is past the relative threshold";
    EXPECT_EQ(R.GetListenedMs(Now() - 60, Now() + 60), 180'000 + 10'000 + 60'000 + 25'000);
}

TEST(HistoryRecorder, IncognitoAndPausedRecordNothing) {
    auto Rec = HistoryRecorder::Open(FreshDb("incognito"), "test");
    ASSERT_TRUE(Rec);
    auto& R = **Rec;
    R.SetIncognito(true);
    R.OnInstanceStarted("secret", Song("secret00001"), {});
    R.OnProgress("secret", 100'000);
    R.OnEnded("secret", PlayEndReason::Completed);
    R.SetIncognito(false);
    R.SetRecordingPaused(true);
    R.OnInstanceStarted("paused", Song("paused00001"), {});
    R.OnEnded("paused", PlayEndReason::Completed);
    R.SetRecordingPaused(false);
    R.Flush();
    EXPECT_TRUE(R.GetRecentPlays(10).empty());
}

TEST(HistoryRecorder, CrashMidPlayIsRecoveredFromCheckpoint) {
    const auto Db = FreshDb("crash");
    {
        auto Rec = HistoryRecorder::Open(Db, "test");
        ASSERT_TRUE(Rec);
        (*Rec)->OnInstanceStarted("open1", Song("crashed0001"), {});
        (*Rec)->OnProgress("open1", 42'000);
        (*Rec)->CheckpointNow();
        // No OnEnded: the process "crashes" here (the recorder is destroyed with the play open).
    }
    auto Rec = HistoryRecorder::Open(Db, "test");
    ASSERT_TRUE(Rec);
    EXPECT_EQ((*Rec)->GetRecoveredOnOpen(), 1);
    const auto Plays = (*Rec)->GetRecentPlays(5);
    ASSERT_EQ(Plays.size(), 1u);
    EXPECT_EQ(Plays[0].ListenedMs, 42'000);
}

TEST(HistoryRecorder, CorruptDatabaseIsQuarantinedAndReplaced) {
    const auto Db = FreshDb("corrupt");
    { std::ofstream(Db, std::ios::binary) << "this is definitely not an sqlite database file, just noise noise noise"; }
    auto Rec = HistoryRecorder::Open(Db, "test");
    ASSERT_TRUE(Rec) << Rec.error().ToString();
    EXPECT_TRUE((*Rec)->WasQuarantinedOnOpen());
    EXPECT_TRUE(std::filesystem::exists(std::filesystem::path(Db) += ".corrupt"));
    (*Rec)->OnInstanceStarted("ok", Song("fresh000001"), {});
    (*Rec)->OnEnded("ok", PlayEndReason::Completed);
    (*Rec)->Flush();
    EXPECT_EQ((*Rec)->GetRecentPlays(5).size(), 1u);
}

TEST(HistoryRecorder, RefusesDatabaseFromANewerVersion) {
    const auto Db = FreshDb("newer");
    {
        sqlite3* H = nullptr;
        ASSERT_EQ(sqlite3_open(Db.string().c_str(), &H), SQLITE_OK);
        sqlite3_exec(H, "PRAGMA user_version=99;", nullptr, nullptr, nullptr);
        sqlite3_close(H);
    }
    auto Rec = HistoryRecorder::Open(Db, "test");
    ASSERT_FALSE(Rec);
    EXPECT_EQ(Rec.error().Code, ErrorCode::InvalidState);
}

TEST(HistoryRecorder, DeleteRangeAlsoFixesRollupsAndDeleteAllWipes) {
    auto Rec = HistoryRecorder::Open(FreshDb("delete"), "test");
    ASSERT_TRUE(Rec);
    auto& R = **Rec;
    for (int I = 0; I < 3; ++I) {
        const std::string Id = "d" + std::to_string(I);
        R.OnInstanceStarted(Id, Song("deleteme001"), {});
        R.OnProgress(Id, 50'000);
        R.OnEnded(Id, PlayEndReason::Completed);
    }
    R.Flush();
    EXPECT_EQ(R.GetListenedMs(Now() - 60, Now() + 60), 150'000);
    ASSERT_TRUE(R.DeleteRange(Now() - 60, Now() + 60));
    EXPECT_TRUE(R.GetRecentPlays(10).empty());
    EXPECT_EQ(R.GetListenedMs(Now() - 60, Now() + 60), 0);
    R.OnInstanceStarted("again", Song("deleteme002"), {});
    R.OnEnded("again", PlayEndReason::Completed);
    ASSERT_TRUE(R.DeleteAll());
    EXPECT_TRUE(R.GetRecentPlays(10).empty());
    const auto Export = std::filesystem::temp_directory_path() / "ytm-history-tests" / "export.json";
    ASSERT_TRUE(R.ExportJson(Export));
    EXPECT_TRUE(std::filesystem::exists(Export));
}
