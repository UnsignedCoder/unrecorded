#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /** @brief Named periods the stats tools and Liner Notes accept (the `period` enum in the MCP schemas). */
    enum class StatsPeriod : std::uint8_t { Today, Last7Days, Last30Days, Last90Days, ThisYear, LastYear, AllTime };

    /** @brief A half-open range of local calendar days, [FromDay, ToDay), in days since 1970-01-01 (local). */
    struct StatsRange {
        /** First day included. */
        std::int64_t FromDay = 0;
        /** First day excluded. */
        std::int64_t ToDay = 0;
        /** Stable label ("last_7_days", "year_2026", ...). */
        std::string Label;
    };

    /** @brief Options that change which plays count. */
    struct StatsOptions {
        /** Leave out plays the AI queued (`source_context` "ai:*"), the "exclude AI plays from Liner Notes" setting. */
        bool bExcludeAiPlays = false;
    };

    /** @brief One artist's listening in a range. Multi-artist tracks credit every artist fully (M10). */
    struct ArtistStat {
        /** Channel id ("UC..."), or empty for an unlinked credit. */
        std::string ChannelId;
        /** Name as last seen (untrusted text: sanitise before showing an AI). */
        std::string Name;
        /** Rendered media time. */
        std::int64_t ListenedMs = 0;
        /** Plays that weren't samples. */
        std::int64_t Plays = 0;
    };

    /** @brief One track's listening in a range. */
    struct TrackStat {
        /** Video id. */
        std::string VideoId;
        /** Title as last seen (untrusted). */
        std::string Title;
        /** Credited artist names in order (untrusted). */
        std::vector<std::string> Artists;
        /** Rendered media time. */
        std::int64_t ListenedMs = 0;
        /** Plays that weren't samples. */
        std::int64_t Plays = 0;
    };

    /** @brief Consecutive listening days. */
    struct StreakStat {
        /** Longest run of consecutive days with any listening, inside the range. */
        int LongestDays = 0;
        /** First day of that run (local day number), 0 when none. */
        std::int64_t LongestFromDay = 0;
        /** Run ending today or yesterday (0 if the range ended earlier or nothing was played). */
        int CurrentDays = 0;
    };

    /**
     * @brief The deterministic "listening personality" (AI_AND_MCP §4): time of day and repeat vs explore.
     *
     * Labels (documented thresholds, no AI involved):
     * - TimeOfDay: the 6-hour block with the most listening: `early_bird` (05-11), `daytime`
     *   (11-17), `evening` (17-23), `night_owl` (23-05). `none` without plays.
     * - Style: `explorer` if DiscoveryRate >= 0.5, `loyalist` if RepeatRatio >= 3 plays per track,
     *   otherwise `balanced`.
     */
    struct ListeningPersonality {
        /** Listened ms per local hour of day (play start hour). */
        std::array<std::int64_t, 24> HourMs{};
        /** Time-of-day label. */
        std::string TimeOfDay = "none";
        /** Plays per distinct track. */
        double RepeatRatio = 0.0;
        /** Style label. */
        std::string Style = "balanced";
    };

    /** @brief Everything Liner Notes and `get_listening_summary` show for a range. */
    struct ListeningSummary {
        /** The range summarised. */
        StatsRange Range;
        /** Total rendered media time. */
        std::int64_t ListenedMs = 0;
        /** Plays that weren't samples. */
        std::int64_t Plays = 0;
        /** Distinct tracks played. */
        std::int64_t DistinctTracks = 0;
        /** Distinct credited artists (Various Artists excluded). */
        std::int64_t DistinctArtists = 0;
        /** Days with any listening. */
        std::int64_t ActiveDays = 0;
        /** Tracks first heard in this range. */
        std::int64_t NewTracks = 0;
        /** Artists first heard in this range. */
        std::int64_t NewArtists = 0;
        /** NewTracks / DistinctTracks (0 when nothing was played). */
        double DiscoveryRate = 0.0;
        /** Streaks. */
        StreakStat Streaks;
        /** The day with the most listening (local day number), 0 when none. */
        std::int64_t MostPlayedDay = 0;
        /** Listening on that day. */
        std::int64_t MostPlayedDayMs = 0;
        /** Personality. */
        ListeningPersonality Personality;
        /** Top five artists. */
        std::vector<ArtistStat> TopArtists;
        /** Top five tracks. */
        std::vector<TrackStat> TopTracks;
    };

    /**
     * @brief Local, deterministic listening statistics from `listening.db` (Phase 13.1).
     *
     * Reads the `daily_rollups` table (one row per local day and track) joined to `tracks`,
     * `track_artists` and `artists`; only the hour-of-day histogram and the "exclude AI plays" mode
     * read `plays` (through its `started_at` index). Budget: a full-year summary over 100k plays in
     * under 200 ms (measured in StatsServiceTests, recorded in docs/PERFORMANCE.md).
     *
     * Privacy: it reads only what HistoryRecorder wrote, so incognito and paused-recording plays
     * (never written) can't appear. Imported history (`imported_history`, 5.9.6) is not read.
     *
     * It opens its **own read-only connection** (WAL lets it read while the recorder's writer
     * thread writes) with the same defensive settings as the recorder, and never opens any other
     * database file.
     *
     * @note Thread-safe: one connection guarded by a mutex. Calls block the caller, so run them on
     *       the TaskPool (the MCP tools do), never on the GUI thread.
     * @see docs/ai/AI_AND_MCP.md §4, HistoryRecorder
     */
    class StatsService {
    public:
        /**
         * @brief Opens `listening.db` read-only. The recorder must have created it first.
         * @param DbFile Path of listening.db.
         * @return The service, or IoError / NotFound.
         */
        static Result<std::unique_ptr<StatsService>> Open(const std::filesystem::path& DbFile);
        ~StatsService();
        StatsService(const StatsService&) = delete;
        StatsService& operator=(const StatsService&) = delete;

        // --- Ranges ---

        /** @brief Today's local day number (days since 1970-01-01 in the current time zone). */
        static std::int64_t TodayLocalDay();
        /**
         * @brief The range of a named period ending today.
         * @param Period The period.
         * @param Today Today's local day number (TodayLocalDay() outside tests).
         */
        static StatsRange RangeFor(StatsPeriod Period, std::int64_t Today);
        /** @brief Calendar year Year as a range (Liner Notes). */
        static StatsRange RangeForYear(int Year);
        /** @brief Parses the schema enum ("today", "last_7_days", ...). nullopt for anything else. */
        static std::optional<StatsPeriod> ParsePeriod(std::string_view Text);
        /** @brief The schema enum value of a period. */
        static const char* PeriodName(StatsPeriod Period);

        // --- Queries ---

        /** @brief The full summary of a range. */
        Result<ListeningSummary> GetSummary(const StatsRange& Range, const StatsOptions& Options = {});
        /**
         * @brief Top artists by listened time.
         * @param Range Days.
         * @param Limit 1..50 (clamped).
         * @param Options Which plays count.
         */
        Result<std::vector<ArtistStat>> GetTopArtists(const StatsRange& Range, int Limit, const StatsOptions& Options = {});
        /** @brief Top tracks by listened time (Limit clamped to 1..50). */
        Result<std::vector<TrackStat>> GetTopTracks(const StatsRange& Range, int Limit, const StatsOptions& Options = {});
        /** @brief Every artist id the user has played (all time), for `exclude_known`. */
        Result<std::set<std::string>> GetKnownArtistIds();
        /** @brief Every video id the user has played (all time), for `exclude_known`. */
        Result<std::set<std::string>> GetKnownVideoIds();

    private:
        StatsService() = default;

        /** sqlite3 handle (opaque here so the header doesn't pull in sqlite3.h). */
        struct Db;
        /** The read-only connection. */
        std::unique_ptr<Db> Database;
        /** Guards Database (SQLite connections aren't shared across threads unguarded). */
        std::mutex Mutex;
    };
} // namespace unsignedhx
