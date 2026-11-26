#include "engine/Public/Stats/StatsService.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <format>
#include <map>
#include <unordered_map>
#include <unordered_set>

#include <sqlite3.h>

#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

namespace {
    /** RAII prepared statement (read-only queries). */
    class Statement {
    public:
        Statement(sqlite3* Db, const std::string& Sql) { sqlite3_prepare_v3(Db, Sql.c_str(), -1, 0, &Stmt, nullptr); }
        ~Statement() { sqlite3_finalize(Stmt); }
        Statement(const Statement&) = delete;
        Statement& operator=(const Statement&) = delete;
        bool Ok() const { return Stmt != nullptr; }
        Statement& Bind(int I, std::int64_t V) { sqlite3_bind_int64(Stmt, I, V); return *this; }
        Statement& Bind(int I, const std::string& V) { sqlite3_bind_text(Stmt, I, V.c_str(), static_cast<int>(V.size()), SQLITE_TRANSIENT); return *this; }
        bool Row() { return Stmt && sqlite3_step(Stmt) == SQLITE_ROW; }
        void Reset() { sqlite3_reset(Stmt); }
        std::int64_t Int(int Col) const { return sqlite3_column_int64(Stmt, Col); }
        std::string Text(int Col) const {
            const auto* T = sqlite3_column_text(Stmt, Col);
            return T ? reinterpret_cast<const char*>(T) : "";
        }

    private:
        sqlite3_stmt* Stmt = nullptr;
    };


    std::int64_t DayOf(const std::chrono::year_month_day Date) {
        return std::chrono::sys_days{Date}.time_since_epoch().count();
    }
} // namespace

struct StatsService::Db {
    sqlite3* Handle = nullptr;
    ~Db() { if (Handle) { sqlite3_close_v2(Handle); } }
};

StatsService::~StatsService() = default;

Result<std::unique_ptr<StatsService>> StatsService::Open(const std::filesystem::path& DbFile) {
    std::error_code Ec;
    if (!std::filesystem::is_regular_file(DbFile, Ec)) {
        return MakeError(ErrorCode::NotFound, "listening.db does not exist yet");
    }
    std::unique_ptr<StatsService> Service(new StatsService());
    Service->Database = std::make_unique<Db>();
    const std::u8string Utf8 = DbFile.u8string();
    const std::string Path(reinterpret_cast<const char*>(Utf8.data()), Utf8.size());
    if (sqlite3_open_v2(Path.c_str(), &Service->Database->Handle, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr) != SQLITE_OK) {
        return MakeError(ErrorCode::IoError, "cannot open listening.db for reading");
    }
    sqlite3* H = Service->Database->Handle;
    // Same defensive posture as the recorder (ADR-0011), plus query_only: this connection can't write.
    sqlite3_db_config(H, SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr);
    sqlite3_db_config(H, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, nullptr);
    sqlite3_limit(H, SQLITE_LIMIT_SQL_LENGTH, 100'000);
    sqlite3_busy_timeout(H, 2000);
    sqlite3_exec(H, "PRAGMA query_only=ON;", nullptr, nullptr, nullptr);
    Statement Probe(H, "SELECT COUNT(*) FROM daily_rollups;");
    if (!Probe.Ok() || !Probe.Row()) {
        return MakeError(ErrorCode::InvalidState, "listening.db has no rollups table");
    }
    return Service;
}

std::int64_t StatsService::TodayLocalDay() {
    const auto Now = std::chrono::system_clock::now();
    const auto Local = std::chrono::current_zone()->to_local(Now);
    return std::chrono::floor<std::chrono::days>(Local).time_since_epoch().count();
}

StatsRange StatsService::RangeFor(const StatsPeriod Period, const std::int64_t Today) {
    const std::chrono::year_month_day Date{std::chrono::sys_days{std::chrono::days{Today}}};
    const std::int64_t YearStart = DayOf(Date.year() / std::chrono::January / 1);
    switch (Period) {
    case StatsPeriod::Today: return {Today, Today + 1, "today"};
    case StatsPeriod::Last7Days: return {Today - 6, Today + 1, "last_7_days"};
    case StatsPeriod::Last30Days: return {Today - 29, Today + 1, "last_30_days"};
    case StatsPeriod::Last90Days: return {Today - 89, Today + 1, "last_90_days"};
    case StatsPeriod::ThisYear: return {YearStart, Today + 1, "this_year"};
    case StatsPeriod::LastYear: return {DayOf((Date.year() - std::chrono::years{1}) / std::chrono::January / 1), YearStart, "last_year"};
    case StatsPeriod::AllTime: return {0, Today + 2, "all_time"}; // +2: a play stamped just past midnight by a skewed clock
    }
    return {Today, Today + 1, "today"};
}

StatsRange StatsService::RangeForYear(const int Year) {
    const std::chrono::year Y{Year};
    return {DayOf(Y / std::chrono::January / 1), DayOf((Y + std::chrono::years{1}) / std::chrono::January / 1), std::format("year_{}", Year)};
}

std::optional<StatsPeriod> StatsService::ParsePeriod(const std::string_view Text) {
    for (const StatsPeriod P : {StatsPeriod::Today, StatsPeriod::Last7Days, StatsPeriod::Last30Days, StatsPeriod::Last90Days,
                                StatsPeriod::ThisYear, StatsPeriod::LastYear, StatsPeriod::AllTime}) {
        if (Text == PeriodName(P)) {
            return P;
        }
    }
    return std::nullopt;
}

const char* StatsService::PeriodName(const StatsPeriod Period) {
    switch (Period) {
    case StatsPeriod::Today: return "today";
    case StatsPeriod::Last7Days: return "last_7_days";
    case StatsPeriod::Last30Days: return "last_30_days";
    case StatsPeriod::Last90Days: return "last_90_days";
    case StatsPeriod::ThisYear: return "this_year";
    case StatsPeriod::LastYear: return "last_year";
    case StatsPeriod::AllTime: return "all_time";
    }
    return "today";
}

namespace {
    /** Per-track totals inside a range. */
    struct TrackAgg {
        std::int64_t Ms = 0;
        std::int64_t Plays = 0;
    };

    /** One credited artist of a track. */
    struct Credit {
        std::string ChannelId;
        std::string Name;
    };

    /** Everything one pass over the range gives (13.1: one scan, aggregated in C++; see PERFORMANCE.md). */
    struct Aggregate {
        std::unordered_map<std::string, TrackAgg> Tracks;
        std::map<std::int64_t, std::int64_t> DayMs;
        std::int64_t Ms = 0;
        std::int64_t Plays = 0;
        /** Listened ms per local hour; filled only when the pass read `plays`. */
        std::array<std::int64_t, 24> HourMs{};
        bool bHasHours = false;
    };

    /**
     * Scans `plays` for the range: local start time, track, listened ms, sampled. Only plays closed
     * normally count (crash-recovered rows have no rollup either, so both paths agree). Wide
     * ranges read the table directly: walking the started_at index means one B-tree seek per row,
     * which measured 17x slower than the scan for a year of 100k plays.
     */
    template <typename RowFn>
    bool ScanPlays(sqlite3* H, const StatsRange& Range, const bool bExcludeAi, RowFn&& OnRow) {
        const bool bWide = Range.ToDay - Range.FromDay > 31;
        Statement Q(H, std::string("SELECT started_at + utc_offset_min*60, video_id, listened_ms, sampled FROM plays") + (bWide ? " NOT INDEXED" : "") +
                           " WHERE started_at >= (?1 - 1)*86400 AND started_at < (?2 + 1)*86400 AND closed_by = 'end'" +
                           (bExcludeAi ? " AND source_context NOT LIKE 'ai:%'" : "") + ";");
        if (!Q.Ok()) {
            return false;
        }
        Q.Bind(1, Range.FromDay).Bind(2, Range.ToDay);
        const std::int64_t FromSec = Range.FromDay * 86400;
        const std::int64_t ToSec = Range.ToDay * 86400;
        while (Q.Row()) {
            const std::int64_t Local = Q.Int(0);
            if (Local < FromSec || Local >= ToSec) {
                continue; // the one-day margin that lets the bounds ignore the UTC offset
            }
            OnRow(Local, Q, Q.Int(2), Q.Int(3) != 0);
        }
        return true;
    }

    /** "Various Artists" compilations are excluded from artist stats (M10). */
    bool IsVariousArtists(const std::string& Name) {
        static constexpr std::string_view Va = "various artists";
        return Name.size() == Va.size() && std::ranges::equal(Name, Va, [](char A, char B) { return std::tolower(static_cast<unsigned char>(A)) == B; });
    }

    /**
     * Per-(day, track) totals for the range: from `daily_rollups` normally; with AI plays excluded,
     * from one pass over `plays` (which also yields the hour histogram).
     */
    Result<Aggregate> Collect(sqlite3* H, const StatsRange& Range, const StatsOptions& Options) {
        Aggregate Out;
        if (Options.bExcludeAiPlays) {
            const bool bOk = ScanPlays(H, Range, true, [&](const std::int64_t Local, Statement& Row, const std::int64_t Ms, const bool bSampled) {
                TrackAgg& T = Out.Tracks[Row.Text(1)];
                T.Ms += Ms;
                T.Plays += bSampled ? 0 : 1;
                Out.DayMs[Local / 86400] += Ms;
                Out.HourMs[static_cast<std::size_t>((Local % 86400) / 3600)] += Ms;
                Out.Ms += Ms;
                Out.Plays += bSampled ? 0 : 1;
            });
            if (!bOk) {
                return MakeError(ErrorCode::IoError, "plays query failed");
            }
            Out.bHasHours = true;
            return Out;
        }
        Statement Q(H, "SELECT day, video_id, listened_ms, plays FROM daily_rollups WHERE day >= ?1 AND day < ?2;");
        if (!Q.Ok()) {
            return MakeError(ErrorCode::IoError, "rollup query failed");
        }
        Q.Bind(1, Range.FromDay).Bind(2, Range.ToDay);
        while (Q.Row()) {
            const std::int64_t Ms = Q.Int(2);
            const std::int64_t Plays = Q.Int(3);
            TrackAgg& T = Out.Tracks[Q.Text(1)];
            T.Ms += Ms;
            T.Plays += Plays;
            Out.DayMs[Q.Int(0)] += Ms;
            Out.Ms += Ms;
            Out.Plays += Plays;
        }
        return Out;
    }

    /** Credits of every track (one scan of track_artists, in credit order). */
    std::unordered_map<std::string, std::vector<Credit>> LoadCredits(sqlite3* H) {
        std::unordered_map<std::string, std::vector<Credit>> Out;
        Statement Q(H, "SELECT ta.video_id, ta.channel_id, COALESCE(a.name,'') FROM track_artists ta LEFT JOIN artists a ON a.channel_id = ta.channel_id ORDER BY ta.video_id, ta.position;");
        while (Q.Row()) {
            Out[Q.Text(0)].push_back(Credit{Q.Text(1), Q.Text(2)});
        }
        return Out;
    }

    /** Artist totals: every credited artist of a track gets the track's full time (M10); Various Artists excluded. */
    std::vector<ArtistStat> RankArtists(const Aggregate& Agg, const std::unordered_map<std::string, std::vector<Credit>>& Credits, const std::size_t Limit) {
        std::unordered_map<std::string, ArtistStat> ById;
        for (const auto& [VideoId, T] : Agg.Tracks) {
            const auto It = Credits.find(VideoId);
            if (It == Credits.end()) {
                continue;
            }
            for (const Credit& C : It->second) {
                if (IsVariousArtists(C.Name)) {
                    continue;
                }
                ArtistStat& A = ById[C.ChannelId];
                A.ChannelId = C.ChannelId;
                A.Name = C.Name;
                A.ListenedMs += T.Ms;
                A.Plays += T.Plays;
            }
        }
        std::vector<ArtistStat> Out;
        Out.reserve(ById.size());
        for (auto& [Id, A] : ById) {
            Out.push_back(std::move(A));
        }
        const auto Better = [](const ArtistStat& L, const ArtistStat& R) { return L.ListenedMs != R.ListenedMs ? L.ListenedMs > R.ListenedMs : L.ChannelId < R.ChannelId; };
        const std::size_t Keep = std::min(Limit, Out.size());
        std::partial_sort(Out.begin(), Out.begin() + static_cast<std::ptrdiff_t>(Keep), Out.end(), Better);
        Out.resize(Keep);
        for (ArtistStat& A : Out) {
            if (A.ChannelId.starts_with("name:")) {
                A.ChannelId.clear(); // an unlinked credit, keyed by name when stored
            }
        }
        return Out;
    }

    /** Top tracks by listened time, with titles and credits. */
    std::vector<TrackStat> RankTracks(sqlite3* H, const Aggregate& Agg, const std::unordered_map<std::string, std::vector<Credit>>& Credits, const std::size_t Limit) {
        std::vector<std::pair<std::string, TrackAgg>> Rows(Agg.Tracks.begin(), Agg.Tracks.end());
        const auto Better = [](const auto& L, const auto& R) { return L.second.Ms != R.second.Ms ? L.second.Ms > R.second.Ms : L.first < R.first; };
        const std::size_t Keep = std::min(Limit, Rows.size());
        std::partial_sort(Rows.begin(), Rows.begin() + static_cast<std::ptrdiff_t>(Keep), Rows.end(), Better);
        Statement Title(H, "SELECT title FROM tracks WHERE video_id = ?1;");
        std::vector<TrackStat> Out;
        for (std::size_t I = 0; I < Keep; ++I) {
            TrackStat Row{Rows[I].first, {}, {}, Rows[I].second.Ms, Rows[I].second.Plays};
            Title.Bind(1, Row.VideoId);
            if (Title.Row()) {
                Row.Title = Title.Text(0);
            }
            Title.Reset();
            if (const auto It = Credits.find(Row.VideoId); It != Credits.end()) {
                for (const Credit& C : It->second) {
                    Row.Artists.push_back(C.Name);
                }
            }
            Out.push_back(std::move(Row));
        }
        return Out;
    }
} // namespace

Result<std::vector<ArtistStat>> StatsService::GetTopArtists(const StatsRange& Range, const int Limit, const StatsOptions& Options) {
    std::scoped_lock Lock(Mutex);
    Result<Aggregate> Agg = Collect(Database->Handle, Range, Options);
    if (!Agg) {
        return std::unexpected(Agg.error());
    }
    return RankArtists(*Agg, LoadCredits(Database->Handle), static_cast<std::size_t>(std::clamp(Limit, 1, 50)));
}

Result<std::vector<TrackStat>> StatsService::GetTopTracks(const StatsRange& Range, const int Limit, const StatsOptions& Options) {
    std::scoped_lock Lock(Mutex);
    Result<Aggregate> Agg = Collect(Database->Handle, Range, Options);
    if (!Agg) {
        return std::unexpected(Agg.error());
    }
    return RankTracks(Database->Handle, *Agg, LoadCredits(Database->Handle), static_cast<std::size_t>(std::clamp(Limit, 1, 50)));
}

Result<ListeningSummary> StatsService::GetSummary(const StatsRange& Range, const StatsOptions& Options) {
    ListeningSummary Out;
    Out.Range = Range;
    std::scoped_lock Lock(Mutex);
    sqlite3* H = Database->Handle;
    auto TT0 = std::chrono::steady_clock::now();
    Result<Aggregate> Agg = Collect(H, Range, Options);
    if (!Agg) {
        return std::unexpected(Agg.error());
    }
    const auto Credits = LoadCredits(H);
    Out.ListenedMs = Agg->Ms;
    Out.Plays = Agg->Plays;
    Out.DistinctTracks = static_cast<std::int64_t>(Agg->Tracks.size());
    Out.ActiveDays = static_cast<std::int64_t>(Agg->DayMs.size());

    // Artists heard in the range (Various Artists excluded).
    std::set<std::string> HeardArtists;
    for (const auto& [VideoId, T] : Agg->Tracks) {
        if (const auto It = Credits.find(VideoId); It != Credits.end()) {
            for (const Credit& C : It->second) {
                if (!IsVariousArtists(C.Name)) {
                    HeardArtists.insert(C.ChannelId);
                }
            }
        }
    }
    Out.DistinctArtists = static_cast<std::int64_t>(HeardArtists.size());

    // "New" = never heard before the range starts (any source, AI or not). A range scan of the
    // rollups' (day, video_id) primary key, so "this year" reads only the earlier days.
    std::unordered_set<std::string> HeardBefore;
    {
        Statement Before(H, "SELECT DISTINCT video_id FROM daily_rollups WHERE day < ?1;");
        Before.Bind(1, Range.FromDay);
        while (Before.Row()) {
            HeardBefore.insert(Before.Text(0));
        }
    }
    std::unordered_set<std::string> ArtistsBefore;
    for (const std::string& VideoId : HeardBefore) {
        if (const auto It = Credits.find(VideoId); It != Credits.end()) {
            for (const Credit& C : It->second) {
                ArtistsBefore.insert(C.ChannelId);
            }
        }
    }
    for (const auto& [VideoId, T] : Agg->Tracks) {
        Out.NewTracks += HeardBefore.contains(VideoId) ? 0 : 1;
    }
    for (const std::string& Id : HeardArtists) {
        Out.NewArtists += ArtistsBefore.contains(Id) ? 0 : 1;
    }

    // Streaks and the most-played day.
    std::int64_t RunStart = 0;
    std::int64_t Previous = 0;
    int Run = 0;
    for (const auto& [Day, Ms] : Agg->DayMs) {
        if (Ms > Out.MostPlayedDayMs) {
            Out.MostPlayedDayMs = Ms;
            Out.MostPlayedDay = Day;
        }
        Run = (Run > 0 && Day == Previous + 1) ? Run + 1 : 1;
        if (Run == 1) {
            RunStart = Day;
        }
        if (Run > Out.Streaks.LongestDays) {
            Out.Streaks.LongestDays = Run;
            Out.Streaks.LongestFromDay = RunStart;
        }
        Previous = Day;
    }
    // The current streak counts only if the range reaches today and the last run ends today or yesterday.
    const std::int64_t Today = TodayLocalDay();
    if (Run > 0 && Range.ToDay > Today && Previous >= Today - 1) {
        Out.Streaks.CurrentDays = Run;
    }

    // Hour of day needs the play rows (rollups are per day). The AI-excluding pass already read them.
    if (Agg->bHasHours) {
        Out.Personality.HourMs = Agg->HourMs;
    } else {
        ScanPlays(H, Range, false, [&](const std::int64_t Local, Statement&, const std::int64_t Ms, bool) {
            Out.Personality.HourMs[static_cast<std::size_t>((Local % 86400) / 3600)] += Ms;
        });
    }

    Out.DiscoveryRate = Out.DistinctTracks > 0 ? static_cast<double>(Out.NewTracks) / static_cast<double>(Out.DistinctTracks) : 0.0;
    Out.Personality.RepeatRatio = Out.DistinctTracks > 0 ? static_cast<double>(Out.Plays) / static_cast<double>(Out.DistinctTracks) : 0.0;
    // Six-hour blocks starting at 05:00: early_bird 05-11, daytime 11-17, evening 17-23, night_owl 23-05.
    static constexpr const char* Blocks[4] = {"early_bird", "daytime", "evening", "night_owl"};
    std::array<std::int64_t, 4> BlockMs{};
    for (std::size_t Hour = 0; Hour < 24; ++Hour) {
        BlockMs[((Hour + 24 - 5) % 24) / 6] += Out.Personality.HourMs[Hour];
    }
    const auto Best = std::max_element(BlockMs.begin(), BlockMs.end());
    Out.Personality.TimeOfDay = *Best > 0 ? Blocks[Best - BlockMs.begin()] : "none";
    if (Out.DistinctTracks == 0) {
        Out.Personality.Style = "balanced";
    } else if (Out.DiscoveryRate >= 0.5) {
        Out.Personality.Style = "explorer";
    } else if (Out.Personality.RepeatRatio >= 3.0) {
        Out.Personality.Style = "loyalist";
    } else {
        Out.Personality.Style = "balanced";
    }
    Out.TopArtists = RankArtists(*Agg, Credits, 5);
    Out.TopTracks = RankTracks(H, *Agg, Credits, 5);
    return Out;
}

Result<std::set<std::string>> StatsService::GetKnownArtistIds() {
    std::scoped_lock Lock(Mutex);
    Statement Q(Database->Handle, "SELECT DISTINCT channel_id FROM track_artists WHERE channel_id NOT LIKE 'name:%';");
    if (!Q.Ok()) {
        return MakeError(ErrorCode::IoError, "known artists query failed");
    }
    std::set<std::string> Out;
    while (Q.Row()) {
        Out.insert(Q.Text(0));
    }
    return Out;
}

Result<std::set<std::string>> StatsService::GetKnownVideoIds() {
    std::scoped_lock Lock(Mutex);
    Statement Q(Database->Handle, "SELECT DISTINCT video_id FROM daily_rollups;");
    if (!Q.Ok()) {
        return MakeError(ErrorCode::IoError, "known tracks query failed");
    }
    std::set<std::string> Out;
    while (Q.Row()) {
        Out.insert(Q.Text(0));
    }
    return Out;
}

} // namespace unsignedhx
