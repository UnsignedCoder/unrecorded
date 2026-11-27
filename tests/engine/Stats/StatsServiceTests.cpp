#include <gtest/gtest.h>

#include <chrono>
#include <format>
#include <random>

#include <sqlite3.h>

#include "engine/Public/History/HistoryRecorder.h"
#include "engine/Public/Stats/StatsService.h"

using namespace unsignedhx;

namespace {
    std::filesystem::path FreshDb(const char* Name) {
        const auto Dir = std::filesystem::temp_directory_path() / "ytm-stats-tests" / Name;
        std::filesystem::remove_all(Dir);
        std::filesystem::create_directories(Dir);
        const auto File = Dir / "listening.db";
        // The recorder owns the schema: create it the real way, then seed rows directly so the
        // days and hours are deterministic (the recorder stamps plays with the wall clock).
        auto Rec = HistoryRecorder::Open(File, "test");
        EXPECT_TRUE(Rec);
        return File;
    }

    /** Seeds plays with explicit local days/hours and rebuilds the rollups the way the recorder does. */
    class Seeder {
    public:
        explicit Seeder(const std::filesystem::path& File) {
            sqlite3_open(File.string().c_str(), &Db);
            sqlite3_exec(Db, "BEGIN;", nullptr, nullptr, nullptr);
        }
        ~Seeder() {
            sqlite3_exec(Db, R"sql(DELETE FROM daily_rollups;
                INSERT INTO daily_rollups(day, video_id, listened_ms, plays)
                SELECT (started_at + utc_offset_min*60)/86400, video_id, SUM(listened_ms), SUM(CASE WHEN sampled=0 THEN 1 ELSE 0 END)
                FROM plays WHERE closed_by='end' GROUP BY 1, 2; COMMIT;)sql", nullptr, nullptr, nullptr);
            sqlite3_close(Db);
        }
        void Track(const std::string& Id, const std::string& Title, const std::vector<std::pair<std::string, std::string>>& Artists) {
            Exec(std::format("INSERT OR IGNORE INTO tracks(video_id,title,duration_ms,first_seen,last_seen) VALUES('{}','{}',200000,0,0);", Id, Title));
            int Pos = 0;
            for (const auto& [ArtistId, Name] : Artists) {
                Exec(std::format("INSERT OR IGNORE INTO artists(channel_id,name) VALUES('{}','{}');", ArtistId, Name));
                Exec(std::format("INSERT OR IGNORE INTO track_artists(video_id,channel_id,position) VALUES('{}','{}',{});", Id, ArtistId, Pos++));
            }
        }
        /** One play on local day Day at local Hour, UTC offset OffsetMin. */
        void Play(const std::string& Id, std::int64_t Day, int Hour, std::int64_t Ms, const std::string& Source = "playlist", bool bSampled = false, int OffsetMin = 60) {
            const std::int64_t Local = Day * 86400 + Hour * 3600;
            const std::int64_t Utc = Local - OffsetMin * 60;
            Exec(std::format(R"sql(INSERT INTO plays(instance_id,video_id,started_at,utc_offset_min,listened_ms,completed,skipped,sampled,closed,closed_by,source_context,clock_source,app_version)
                                   VALUES('p{}','{}',{},{},{},1,0,{},1,'end','{}','native','t');)sql", Next++, Id, Utc, OffsetMin, Ms, bSampled ? 1 : 0, Source));
        }
        void Exec(const std::string& Sql) { ASSERT_EQ(sqlite3_exec(Db, Sql.c_str(), nullptr, nullptr, nullptr), SQLITE_OK) << Sql; }
        sqlite3* Db = nullptr;
        int Next = 0;
    };

    constexpr std::int64_t Day0 = 20'000; // 2024-10-04
} // namespace

TEST(StatsService, RangesAreLocalDaysAndYearsAreCalendarYears) {
    const std::int64_t Today = StatsService::RangeForYear(2026).FromDay + 40; // 2026-02-10
    EXPECT_EQ(StatsService::RangeFor(StatsPeriod::Today, Today).FromDay, Today);
    EXPECT_EQ(StatsService::RangeFor(StatsPeriod::Last7Days, Today).ToDay - StatsService::RangeFor(StatsPeriod::Last7Days, Today).FromDay, 7);
    EXPECT_EQ(StatsService::RangeFor(StatsPeriod::ThisYear, Today).FromDay, StatsService::RangeForYear(2026).FromDay);
    EXPECT_EQ(StatsService::RangeFor(StatsPeriod::LastYear, Today).FromDay, StatsService::RangeForYear(2025).FromDay);
    EXPECT_EQ(StatsService::RangeFor(StatsPeriod::LastYear, Today).ToDay, StatsService::RangeForYear(2026).FromDay);
    EXPECT_EQ(StatsService::RangeForYear(2024).ToDay - StatsService::RangeForYear(2024).FromDay, 366) << "leap year";
    EXPECT_EQ(StatsService::ParsePeriod("last_30_days"), StatsPeriod::Last30Days);
    EXPECT_FALSE(StatsService::ParsePeriod("last_30_days; DROP TABLE plays"));
}

TEST(StatsService, SummaryTopListsDiscoveryStreaksAndPersonality) {
    const auto File = FreshDb("summary");
    {
        Seeder S(File);
        S.Track("aaaaaaaaaa1", "One", {{"UCa", "Artist A"}, {"UCb", "Artist B"}}); // multi-artist: both get full credit
        S.Track("aaaaaaaaaa2", "Two", {{"UCa", "Artist A"}});
        S.Track("aaaaaaaaaa3", "Three", {{"UCva", "Various Artists"}});
        S.Track("aaaaaaaaaa4", "Old", {{"UCold", "Old Artist"}});
        S.Play("aaaaaaaaaa4", Day0 - 100, 12, 100'000); // before the range: Old is known, not new
        S.Play("aaaaaaaaaa4", Day0, 23, 50'000);
        S.Play("aaaaaaaaaa1", Day0, 23, 200'000);
        S.Play("aaaaaaaaaa1", Day0 + 1, 2, 200'000);
        S.Play("aaaaaaaaaa2", Day0 + 2, 1, 150'000);
        S.Play("aaaaaaaaaa2", Day0 + 2, 1, 5'000, "playlist", true); // a sample: time counts, play doesn't
        S.Play("aaaaaaaaaa3", Day0 + 5, 14, 90'000);
    }
    auto Stats = StatsService::Open(File);
    ASSERT_TRUE(Stats) << Stats.error().ToString();
    const StatsRange Range{Day0, Day0 + 7, "test"};
    auto Sum = (*Stats)->GetSummary(Range);
    ASSERT_TRUE(Sum) << Sum.error().ToString();
    EXPECT_EQ(Sum->ListenedMs, 50'000 + 200'000 + 200'000 + 150'000 + 5'000 + 90'000);
    EXPECT_EQ(Sum->Plays, 5);
    EXPECT_EQ(Sum->DistinctTracks, 4);
    EXPECT_EQ(Sum->DistinctArtists, 3) << "Various Artists is excluded";
    EXPECT_EQ(Sum->ActiveDays, 4);
    EXPECT_EQ(Sum->NewTracks, 3);
    EXPECT_EQ(Sum->NewArtists, 2) << "A and B are new; Old was heard before; VA excluded";
    EXPECT_DOUBLE_EQ(Sum->DiscoveryRate, 0.75);
    EXPECT_EQ(Sum->Streaks.LongestDays, 3);
    EXPECT_EQ(Sum->Streaks.LongestFromDay, Day0);
    EXPECT_EQ(Sum->Streaks.CurrentDays, 0) << "the range ended long ago";
    EXPECT_EQ(Sum->MostPlayedDay, Day0);
    EXPECT_EQ(Sum->Personality.TimeOfDay, "night_owl");
    EXPECT_EQ(Sum->Personality.Style, "explorer");
    EXPECT_EQ(Sum->Personality.HourMs[23], 250'000);
    ASSERT_FALSE(Sum->TopArtists.empty());
    EXPECT_EQ(Sum->TopArtists[0].ChannelId, "UCa");
    EXPECT_EQ(Sum->TopArtists[0].ListenedMs, 200'000 + 200'000 + 155'000);
    ASSERT_GE(Sum->TopArtists.size(), 2u);
    EXPECT_EQ(Sum->TopArtists[1].ChannelId, "UCb") << "full credit to each artist of a multi-artist track";
    ASSERT_FALSE(Sum->TopTracks.empty());
    EXPECT_EQ(Sum->TopTracks[0].VideoId, "aaaaaaaaaa1");
    EXPECT_EQ(Sum->TopTracks[0].Artists, (std::vector<std::string>{"Artist A", "Artist B"}));

    auto Known = (*Stats)->GetKnownArtistIds();
    ASSERT_TRUE(Known);
    EXPECT_TRUE(Known->contains("UCold"));
}

TEST(StatsService, ExcludingAiPlaysUsesThePlaysTable) {
    const auto File = FreshDb("ai");
    {
        Seeder S(File);
        S.Track("aaaaaaaaaa1", "Mine", {{"UCa", "A"}});
        S.Track("aaaaaaaaaa2", "Theirs", {{"UCb", "B"}});
        S.Play("aaaaaaaaaa1", Day0, 10, 100'000);
        S.Play("aaaaaaaaaa2", Day0, 11, 300'000, "ai:client-1");
    }
    auto Stats = StatsService::Open(File);
    ASSERT_TRUE(Stats);
    const StatsRange Range{Day0, Day0 + 1, "t"};
    EXPECT_EQ((*Stats)->GetSummary(Range)->ListenedMs, 400'000);
    auto Without = (*Stats)->GetSummary(Range, {.bExcludeAiPlays = true});
    ASSERT_TRUE(Without);
    EXPECT_EQ(Without->ListenedMs, 100'000);
    EXPECT_EQ(Without->TopTracks.size(), 1u);
    EXPECT_EQ(Without->TopTracks[0].VideoId, "aaaaaaaaaa1");
}

TEST(StatsService, IncognitoPlaysNeverReachStats) {
    const auto Dir = std::filesystem::temp_directory_path() / "ytm-stats-tests" / "incognito";
    std::filesystem::remove_all(Dir);
    std::filesystem::create_directories(Dir);
    auto Rec = HistoryRecorder::Open(Dir / "listening.db", "test");
    ASSERT_TRUE(Rec);
    Track Secret;
    Secret.VideoId = "secretsecre";
    Secret.Title = "Secret Song";
    Secret.DurationSeconds = 100;
    Secret.Artists = {{"UCsecret", "Secret Artist"}};
    Track Normal = Secret;
    Normal.VideoId = "normalnorma";
    Normal.Title = "Normal Song";
    Normal.Artists = {{"UCnormal", "Normal Artist"}};
    (*Rec)->SetIncognito(true);
    (*Rec)->OnInstanceStarted("s", Secret, {});
    (*Rec)->OnProgress("s", 100'000);
    (*Rec)->OnEnded("s", PlayEndReason::Completed);
    (*Rec)->SetIncognito(false);
    (*Rec)->OnInstanceStarted("n", Normal, {});
    (*Rec)->OnProgress("n", 100'000);
    (*Rec)->OnEnded("n", PlayEndReason::Completed);
    (*Rec)->Flush();
    auto Stats = StatsService::Open(Dir / "listening.db");
    ASSERT_TRUE(Stats);
    const auto Range = StatsService::RangeFor(StatsPeriod::AllTime, StatsService::TodayLocalDay());
    auto Sum = (*Stats)->GetSummary(Range);
    ASSERT_TRUE(Sum);
    EXPECT_EQ(Sum->DistinctTracks, 1);
    ASSERT_EQ(Sum->TopTracks.size(), 1u);
    EXPECT_EQ(Sum->TopTracks[0].Title, "Normal Song");
    EXPECT_FALSE((*Stats)->GetKnownArtistIds()->contains("UCsecret"));
    EXPECT_EQ(Sum->Streaks.CurrentDays, 1) << "played today";
}

TEST(StatsService, MissingDatabaseIsNotFoundAndNothingIsCreated) {
    const auto File = std::filesystem::temp_directory_path() / "ytm-stats-tests" / "missing" / "listening.db";
    std::filesystem::remove_all(File.parent_path());
    auto Stats = StatsService::Open(File);
    ASSERT_FALSE(Stats);
    EXPECT_EQ(Stats.error().Code, ErrorCode::NotFound);
    EXPECT_FALSE(std::filesystem::exists(File));
}

// 13.1 budget (docs/PERFORMANCE.md): a full-year summary over 100k plays in under 200 ms.
TEST(StatsService, PerfBudgetYearSummaryOver100kPlays) {
    const auto File = FreshDb("perf");
    {
        Seeder S(File);
        std::mt19937 Rng(7);
        for (int T = 0; T < 5'000; ++T) {
            const std::string Id = std::format("v{:010d}", T);
            S.Track(Id, std::format("Track {}", T), {{std::format("UC{:05d}", T % 800), std::format("Artist {}", T % 800)}});
        }
        std::uniform_int_distribution<int> TrackPick(0, 4'999);
        std::uniform_int_distribution<int> DayPick(0, 364);
        std::uniform_int_distribution<int> HourPick(0, 23);
        for (int P = 0; P < 100'000; ++P) {
            S.Play(std::format("v{:010d}", TrackPick(Rng)), Day0 + DayPick(Rng), HourPick(Rng), 180'000);
        }
    }
    auto Stats = StatsService::Open(File);
    ASSERT_TRUE(Stats);
    const StatsRange Year{Day0, Day0 + 365, "year"};
    (void)(*Stats)->GetSummary(Year); // warm the page cache, as a second open would be
    const auto Start = std::chrono::steady_clock::now();
    auto Sum = (*Stats)->GetSummary(Year);
    const auto Ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - Start).count();
    ASSERT_TRUE(Sum);
    EXPECT_EQ(Sum->Plays, 100'000);
    const auto AiStart = std::chrono::steady_clock::now();
    auto SumNoAi = (*Stats)->GetSummary(Year, {.bExcludeAiPlays = true});
    const auto AiMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - AiStart).count();
    ASSERT_TRUE(SumNoAi);
    RecordProperty("summary_ms", static_cast<int>(Ms));
    RecordProperty("summary_exclude_ai_ms", static_cast<int>(AiMs));
    std::printf("[perf] year summary over 100k plays: %lld ms (rollups), %lld ms (excluding AI plays)\n", static_cast<long long>(Ms), static_cast<long long>(AiMs));
#ifdef NDEBUG
    EXPECT_LT(Ms, 200);
    EXPECT_LT(AiMs, 200);
#else
    // Debug SQLite is unoptimised and the dev box runs parallel builds: a loose bound here, the
    // 200 ms budget is asserted in release (measured 44 ms, PERFORMANCE.md).
    EXPECT_LT(Ms, 3000) << "debug build: the 200 ms budget is checked in release";
#endif
}
