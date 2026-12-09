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

namespace {
    /** Row count of a table, read through a separate connection (UTF-8 path). */
    std::int64_t CountRows(const std::filesystem::path& Db, const char* Table) {
        sqlite3* H = nullptr;
        const std::u8string Path = Db.u8string();
        if (sqlite3_open_v2(reinterpret_cast<const char*>(Path.c_str()), &H, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
            sqlite3_close(H);
            return -1;
        }
        sqlite3_stmt* S = nullptr;
        sqlite3_prepare_v2(H, (std::string("SELECT COUNT(*) FROM ") + Table + ";").c_str(), -1, &S, nullptr);
        const std::int64_t N = sqlite3_step(S) == SQLITE_ROW ? sqlite3_column_int64(S, 0) : -1;
        sqlite3_finalize(S);
        sqlite3_close(H);
        return N;
    }

    void Play(HistoryRecorder& R, const std::string& InstanceId, const Track& T) {
        R.OnInstanceStarted(InstanceId, T, {});
        R.OnProgress(InstanceId, 60'000);
        R.OnEnded(InstanceId, PlayEndReason::Completed);
    }
} // namespace

TEST(HistoryRecorder, DeletePlayRemovesOrphanTracksAndArtistsButKeepsSharedOnes) {
    const auto Db = FreshDb("orphans");
    auto Rec = HistoryRecorder::Open(Db, "test");
    ASSERT_TRUE(Rec);
    Track Other = Song("otherSong01");
    Other.Artists = {{"UCotherArtist", "Only Here"}};
    Play(**Rec, "a", Song("sharedSong1"));
    Play(**Rec, "b", Other);
    Play(**Rec, "c", Song("sharedSong1"));
    (*Rec)->Flush();
    EXPECT_EQ(CountRows(Db, "tracks"), 2);
    EXPECT_EQ(CountRows(Db, "artists"), 3);

    ASSERT_TRUE((*Rec)->DeletePlay("b"));
    EXPECT_EQ((*Rec)->GetRecentPlays(10).size(), 2u);
    EXPECT_EQ(CountRows(Db, "tracks"), 1) << "the deleted play's track row would still say it was played";
    EXPECT_EQ(CountRows(Db, "artists"), 2) << "artist only credited on the deleted track is gone";
    EXPECT_EQ(CountRows(Db, "daily_rollups"), 1);

    ASSERT_TRUE((*Rec)->DeletePlay("a"));
    EXPECT_EQ(CountRows(Db, "tracks"), 1) << "still referenced by play c";
    ASSERT_TRUE((*Rec)->DeletePlay("c"));
    EXPECT_EQ(CountRows(Db, "tracks"), 0);
    EXPECT_EQ(CountRows(Db, "artists"), 0);
    EXPECT_EQ(CountRows(Db, "track_artists"), 0);
    EXPECT_EQ(CountRows(Db, "daily_rollups"), 0);
}

TEST(HistoryRecorder, DeletingAnOpenPlayStopsItFromBeingCheckpointedBack) {
    auto Rec = HistoryRecorder::Open(FreshDb("openplay"), "test");
    ASSERT_TRUE(Rec);
    auto& R = **Rec;
    R.OnInstanceStarted("live", Song("playingNow1"), {});
    R.OnProgress("live", 20'000);
    R.CheckpointNow();
    ASSERT_EQ(R.GetRecentPlays(10).size(), 1u);
    ASSERT_TRUE(R.DeleteRange(Now() - 60, Now() + 60));
    R.OnProgress("live", 20'000);
    R.CheckpointNow();
    R.OnEnded("live", PlayEndReason::Completed);
    R.Flush();
    EXPECT_TRUE(R.GetRecentPlays(10).empty()) << "the in-memory open play must not resurrect the deleted row";

    R.OnInstanceStarted("live2", Song("playingNow2"), {});
    R.CheckpointNow();
    ASSERT_TRUE(R.DeletePlay("live2"));
    R.OnEnded("live2", PlayEndReason::Completed);
    R.Flush();
    EXPECT_TRUE(R.GetRecentPlays(10).empty());
}

namespace {
    /** SUM(listened_ms) of daily_rollups, read through a separate connection. */
    std::int64_t RollupMs(const std::filesystem::path& Db) {
        sqlite3* H = nullptr;
        const std::u8string Path = Db.u8string();
        if (sqlite3_open_v2(reinterpret_cast<const char*>(Path.c_str()), &H, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
            sqlite3_close(H);
            return -1;
        }
        sqlite3_stmt* S = nullptr;
        sqlite3_prepare_v2(H, "SELECT COALESCE(SUM(listened_ms), 0) FROM daily_rollups;", -1, &S, nullptr);
        const std::int64_t N = sqlite3_step(S) == SQLITE_ROW ? sqlite3_column_int64(S, 0) : -1;
        sqlite3_finalize(S);
        sqlite3_close(H);
        return N;
    }
} // namespace

TEST(HistoryRecorder, RebuiltRollupsCountOnlyPlaysThatEndedLikeTheStatsDo) {
    // ADR-0235: deleting a play rebuilt its day's rollups from every row of that day, including
    // a still-open play's checkpoint (counted again when it closes) and a crash-recovered play
    // (which never gets a rollup and which the stats leave out).
    const auto Db = FreshDb("rebuild-closed-only");
    {
        auto Rec = HistoryRecorder::Open(Db, "test");
        ASSERT_TRUE(Rec);
        (*Rec)->OnInstanceStarted("crashed", Song("crashedSng1"), {});
        (*Rec)->OnProgress("crashed", 42'000);
        (*Rec)->CheckpointNow();
    }
    auto Rec = HistoryRecorder::Open(Db, "test");
    ASSERT_TRUE(Rec);
    auto& R = **Rec;
    ASSERT_EQ(R.GetRecoveredOnOpen(), 1);
    Play(R, "kept", Song("keptSong001"));      // 60 s, ended
    Play(R, "deleted", Song("deletedSng1"));   // 60 s, ended
    R.OnInstanceStarted("open", Song("openSong001"), {});
    R.OnProgress("open", 30'000);
    R.CheckpointNow();
    R.Flush();
    ASSERT_EQ(RollupMs(Db), 120'000) << "only ended plays have rollups";

    ASSERT_TRUE(R.DeletePlay("deleted"));
    EXPECT_EQ(RollupMs(Db), 60'000) << "the rebuild must not pick up the open or the recovered play";

    R.OnProgress("open", 50'000); // progress adds up: 80 s in all
    R.OnEnded("open", PlayEndReason::Completed);
    R.Flush();
    EXPECT_EQ(RollupMs(Db), 140'000) << "the open play is counted once, when it ends";
}

TEST(HistoryRecorder, DeleteAllRemovesQuarantinedAndBackupCopies) {
    const auto Db = FreshDb("residue");
    const auto Dir = Db.parent_path();
    auto Rec = HistoryRecorder::Open(Db, "test");
    ASSERT_TRUE(Rec);
    Play(**Rec, "x", Song("residue0001"));
    (*Rec)->Flush();
    for (const char* Name : {"listening.db.corrupt", "listening.db.v1.bak", "listening.db.corrupt-wal", "other.db.bak", "listening.dbx.bak"}) {
        std::ofstream(Dir / Name) << "old history";
    }
    ASSERT_TRUE((*Rec)->DeleteAll());
    EXPECT_FALSE(std::filesystem::exists(Dir / "listening.db.corrupt"));
    EXPECT_FALSE(std::filesystem::exists(Dir / "listening.db.v1.bak"));
    EXPECT_FALSE(std::filesystem::exists(Dir / "listening.db.corrupt-wal"));
    EXPECT_TRUE(std::filesystem::exists(Dir / "other.db.bak")) << "only our own database's copies";
    EXPECT_TRUE(std::filesystem::exists(Dir / "listening.dbx.bak"));
    EXPECT_TRUE(std::filesystem::exists(Db));
    EXPECT_EQ(CountRows(Db, "tracks"), 0);
}

TEST(HistoryRecorder, PathsWithQuotesAndNonAsciiAreBoundNotSpliced) {
    const auto Root = std::filesystem::temp_directory_path() / "ytm-history-tests" / u8"quote's ü日本";
    std::filesystem::remove_all(Root);
    std::filesystem::create_directories(Root);
    const auto Db = Root / "listening.db";
    auto Rec = HistoryRecorder::Open(Db, "test");
    ASSERT_TRUE(Rec) << Rec.error().ToString();
    Play(**Rec, "q", Song("quoteSong01"));
    (*Rec)->Flush();
    EXPECT_TRUE(std::filesystem::exists(Db)) << "opened at the real UTF-8 path, not a mangled ANSI one";

    // A crafted name that would end the string literal and append SQL if spliced in.
    const auto Backup = Root / "x'; DROP TABLE plays; --.bak";
    ASSERT_TRUE((*Rec)->WriteBackup(Backup));
    EXPECT_TRUE(std::filesystem::exists(Backup));
    EXPECT_EQ(CountRows(Backup, "plays"), 1);
    EXPECT_EQ((*Rec)->GetRecentPlays(10).size(), 1u) << "nothing was injected into the live database";
}

TEST(HistoryRecorder, RecentPlaysCarryArtistsAlbumAndDurationForTheHistoryPage) {
    auto Rec = HistoryRecorder::Open(FreshDb("recent-details"), "test");
    ASSERT_TRUE(Rec);
    auto& R = **Rec;
    Track T = Song("detail00001", 200);
    T.bExplicit = true;
    R.OnInstanceStarted("d1", T, {});
    R.OnProgress("d1", 200'000);
    R.OnEnded("d1", PlayEndReason::Completed);
    R.OnInstanceStarted("d2", T, {}); // a replay: same artists, looked up once
    R.OnProgress("d2", 5'000);
    R.OnEnded("d2", PlayEndReason::Skipped);
    R.Flush();

    const auto Plays = R.GetRecentPlays(10);
    ASSERT_EQ(Plays.size(), 2u);
    for (const PlayRecord& P : Plays) {
        EXPECT_EQ(P.Title, "Song detail00001");
        ASSERT_EQ(P.Artists.size(), 2u);
        EXPECT_EQ(P.Artists[0].Id, "UCartistA");
        EXPECT_EQ(P.Artists[0].Name, "Artist A");
        EXPECT_EQ(P.Artists[1].Id, "") << "unlinked credits come back without the internal name: key";
        EXPECT_EQ(P.Artists[1].Name, "Unlinked B");
        EXPECT_EQ(P.AlbumId, "MPREb_x");
        EXPECT_EQ(P.AlbumName, "Album");
        EXPECT_EQ(P.DurationMs, 200'000);
        EXPECT_TRUE(P.bExplicit);
    }
}
