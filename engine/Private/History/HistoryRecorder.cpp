#include "engine/Public/History/HistoryRecorder.h"

#include <format>
#include <fstream>
#include <future>

#include <sqlite3.h>
#include <nlohmann/json.hpp>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/FsNoThrow.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/SafeFs.h"

namespace unsignedhx {

namespace {
    constexpr int SchemaVersion = 2;

    std::int64_t NowUtc() {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    int LocalOffsetMinutes() {
        return static_cast<int>(std::chrono::duration_cast<std::chrono::minutes>(
            std::chrono::current_zone()->get_info(std::chrono::system_clock::now()).offset).count());
    }

    /** RAII prepared statement. */
    class Statement {
    public:
        Statement(sqlite3* Db, const char* Sql) { sqlite3_prepare_v3(Db, Sql, -1, 0, &Stmt, nullptr); }
        ~Statement() { sqlite3_finalize(Stmt); }
        Statement(const Statement&) = delete;
        Statement& operator=(const Statement&) = delete;
        bool Ok() const { return Stmt != nullptr; }
        Statement& Bind(int I, std::int64_t V) { sqlite3_bind_int64(Stmt, I, V); return *this; }
        Statement& Bind(int I, const std::string& V) { sqlite3_bind_text(Stmt, I, V.c_str(), static_cast<int>(V.size()), SQLITE_TRANSIENT); return *this; }
        int Step() { return sqlite3_step(Stmt); }
        void Reset() { sqlite3_reset(Stmt); sqlite3_clear_bindings(Stmt); }
        std::int64_t Int(int Col) const { return sqlite3_column_int64(Stmt, Col); }
        std::string Text(int Col) const {
            const auto* T = sqlite3_column_text(Stmt, Col);
            return T ? reinterpret_cast<const char*>(T) : "";
        }

    private:
        sqlite3_stmt* Stmt = nullptr;
    };

    /** SQLite takes UTF-8 paths on Windows; path::string() would use the ANSI code page (lossy, can throw). */
    std::string Utf8Path(const std::filesystem::path& Path) {
        const std::u8string Text = Path.u8string();
        return {reinterpret_cast<const char*>(Text.data()), Text.size()};
    }

    bool Exec(sqlite3* Db, const char* Sql) {
        char* Message = nullptr;
        const int Rc = sqlite3_exec(Db, Sql, nullptr, nullptr, &Message);
        if (Rc != SQLITE_OK) {
            YTM_LOG(LogLibrary, Error, "SQLite error: {}", Message ? Message : "?");
            sqlite3_free(Message);
            return false;
        }
        return true;
    }

    constexpr const char* SchemaV1 = R"sql(
        CREATE TABLE IF NOT EXISTS tracks(
            video_id TEXT PRIMARY KEY, title TEXT NOT NULL, album_id TEXT, album TEXT,
            duration_ms INTEGER NOT NULL DEFAULT 0, explicit INTEGER NOT NULL DEFAULT 0,
            first_seen INTEGER NOT NULL, last_seen INTEGER NOT NULL);
        CREATE TABLE IF NOT EXISTS artists(channel_id TEXT PRIMARY KEY, name TEXT NOT NULL);
        CREATE TABLE IF NOT EXISTS track_artists(
            video_id TEXT NOT NULL REFERENCES tracks(video_id) ON DELETE CASCADE,
            channel_id TEXT NOT NULL, position INTEGER NOT NULL, PRIMARY KEY(video_id, channel_id));
        CREATE TABLE IF NOT EXISTS plays(
            id INTEGER PRIMARY KEY, instance_id TEXT NOT NULL UNIQUE, video_id TEXT NOT NULL,
            started_at INTEGER NOT NULL, utc_offset_min INTEGER NOT NULL, listened_ms INTEGER NOT NULL DEFAULT 0,
            completed INTEGER NOT NULL DEFAULT 0, skipped INTEGER NOT NULL DEFAULT 0, sampled INTEGER NOT NULL DEFAULT 0,
            closed INTEGER NOT NULL DEFAULT 0, closed_by TEXT, source_context TEXT NOT NULL,
            offline INTEGER NOT NULL DEFAULT 0, jam INTEGER NOT NULL DEFAULT 0, clock_source TEXT NOT NULL, app_version TEXT NOT NULL);
        CREATE INDEX IF NOT EXISTS plays_started ON plays(started_at);
        CREATE INDEX IF NOT EXISTS plays_video_started ON plays(video_id, started_at);
        CREATE TABLE IF NOT EXISTS daily_rollups(
            day INTEGER NOT NULL, video_id TEXT NOT NULL, listened_ms INTEGER NOT NULL, plays INTEGER NOT NULL,
            PRIMARY KEY(day, video_id));
    )sql";

    /**
     * v2 (plan 5.9.6): the one-time YTM history import lives in its own table, never in `plays`
     * or `daily_rollups`, so no stat can count it by accident. `meta` holds the import progress.
     */
    constexpr const char* SchemaV2 = R"sql(
        CREATE TABLE IF NOT EXISTS imported_history(
            id INTEGER PRIMARY KEY, video_id TEXT NOT NULL, title TEXT NOT NULL, artists TEXT NOT NULL,
            album TEXT NOT NULL, bucket TEXT NOT NULL, ordinal INTEGER NOT NULL, also_recorded INTEGER NOT NULL DEFAULT 0,
            imported_at INTEGER NOT NULL, UNIQUE(video_id, bucket));
        CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value TEXT NOT NULL);
    )sql";

    /** Key of the import progress row in `meta`. */
    constexpr const char* BackfillMetaKey = "history_backfill";

    /** Stored name of a BackfillState. */
    const char* BackfillStateName(const BackfillState State) {
        switch (State) {
            case BackfillState::NotStarted: return "not_started";
            case BackfillState::InProgress: return "in_progress";
            case BackfillState::Done:       return "done";
        }
        return "not_started";
    }

    /** Consistent copy of the database. The path is a bound parameter, so quotes in it can't become SQL. */
    bool VacuumInto(sqlite3* H, const std::filesystem::path& OutFile) {
        // SQLite opens the file by name and would write through a planted link (M0-10): refuse a
        // link at the name or in a folder below the data root.
        if (Result<void> Links = SafeFs::RefuseLinks(OutFile); !Links) {
            YTM_LOG(LogLibrary, Warning, "Not writing a database copy: {}", Links.error().ToString());
            return false;
        }
        Statement Backup(H, "VACUUM INTO ?1;");
        Backup.Bind(1, Utf8Path(OutFile));
        return Backup.Ok() && Backup.Step() == SQLITE_DONE;
    }

    /**
     * Writer thread: deletes the plays a filter selects and rebuilds the rollups of the days they
     * touched from what remains (rollups must not outlive deleted plays). Only plays that ended
     * count, as in ClosePlay and StatsService: an open play's checkpoint row gets its rollup when
     * it ends, and a crash-recovered row never gets one (ADR-0235). DaysSql and DeleteSql
     * share the filter's parameters; Bind sets them on a statement. Runs in one transaction.
     */
    template <typename BindFn>
    bool DeletePlaysAndRebuildRollups(sqlite3* H, const char* DaysSql, const char* DeleteSql, BindFn Bind) {
        if (!Exec(H, "BEGIN;")) {
            return false;
        }
        Statement Days(H, DaysSql);
        Bind(Days);
        std::vector<std::int64_t> AffectedDays;
        while (Days.Step() == SQLITE_ROW) { AffectedDays.push_back(Days.Int(0)); }
        Statement Delete(H, DeleteSql);
        Bind(Delete);
        bool bOk = Days.Ok() && Delete.Ok() && Delete.Step() == SQLITE_DONE;
        for (const std::int64_t D : AffectedDays) {
            Statement Clear(H, "DELETE FROM daily_rollups WHERE day=?1;");
            Clear.Bind(1, D);
            bOk = bOk && Clear.Step() == SQLITE_DONE;
            Statement Rebuild(H, R"sql(INSERT INTO daily_rollups(day, video_id, listened_ms, plays)
                                       SELECT ?1, video_id, SUM(listened_ms), SUM(CASE WHEN sampled=0 THEN 1 ELSE 0 END) FROM plays
                                       WHERE (started_at + utc_offset_min*60)/86400 = ?1 AND closed_by = 'end' GROUP BY video_id;)sql");
            Rebuild.Bind(1, D);
            bOk = bOk && Rebuild.Step() == SQLITE_DONE;
        }
        if (!bOk) {
            Exec(H, "ROLLBACK;");
            return false;
        }
        return Exec(H, "COMMIT;");
    }
} // namespace

struct HistoryRecorder::Db {
    sqlite3* Handle = nullptr;
    ~Db() { if (Handle) { sqlite3_close_v2(Handle); } }
};

Result<std::unique_ptr<HistoryRecorder>> HistoryRecorder::Open(const std::filesystem::path& DbFile, std::string InAppVersion) {
    std::unique_ptr<HistoryRecorder> Recorder(new HistoryRecorder());
    Recorder->AppVersion = std::move(InAppVersion);
    Recorder->DbPath = DbFile;
    std::error_code Ec;
    std::filesystem::create_directories(DbFile.parent_path(), Ec);
    // SQLite opens these by name; none of them may be a link (M0-10).
    for (const char* Suffix : {"", "-wal", "-shm"}) {
        if (Result<void> Links = SafeFs::RefuseLinks(std::filesystem::path(DbFile) += Suffix); !Links) {
            return std::unexpected(Links.error());
        }
    }

    const auto OpenDb = [&]() -> bool {
        Recorder->Database = std::make_unique<Db>();
        const std::string Path = Utf8Path(DbFile);
        if (sqlite3_open_v2(Path.c_str(), &Recorder->Database->Handle, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX, nullptr) != SQLITE_OK) {
            return false;
        }
        sqlite3* H = Recorder->Database->Handle;
        sqlite3_db_config(H, SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr);
        sqlite3_db_config(H, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, nullptr);
        sqlite3_limit(H, SQLITE_LIMIT_SQL_LENGTH, 100'000);
        sqlite3_busy_timeout(H, 2000);
        Statement Check(H, "PRAGMA quick_check;");
        return Check.Ok() && Check.Step() == SQLITE_ROW && Check.Text(0) == "ok";
    };

    if (!OpenDb()) {
        // Corrupt or unreadable: quarantine and start fresh, and tell the user (never silent).
        Recorder->Database.reset();
        std::filesystem::path Quarantine = DbFile;
        Quarantine += ".corrupt";
        if (Result<void> Moved = SafeFs::Rename(DbFile, Quarantine, true); !Moved) {
            YTM_LOG(LogLibrary, Warning, "Couldn't quarantine listening.db: {}", Moved.error().ToString());
        }
        std::filesystem::remove(std::filesystem::path(DbFile) += "-wal", Ec);
        std::filesystem::remove(std::filesystem::path(DbFile) += "-shm", Ec);
        Recorder->bQuarantinedOnOpen = true;
        YTM_LOG(LogLibrary, Error, "listening.db failed integrity check; moved aside and recreated");
        if (!OpenDb()) {
            return MakeError(ErrorCode::IoError, "cannot open listening database");
        }
    }

    sqlite3* H = Recorder->Database->Handle;
    Exec(H, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL; PRAGMA foreign_keys=ON; PRAGMA secure_delete=ON;");
    // Scoped so the statement is finalized before VACUUM INTO: a statement still in progress made
    // every pre-migration backup fail ("SQL statements in progress"; found by MigratesAVersionOneDatabase).
    const int Current = [H] {
        Statement Version(H, "PRAGMA user_version;");
        return (Version.Step() == SQLITE_ROW) ? static_cast<int>(Version.Int(0)) : 0;
    }();
    if (Current > SchemaVersion) {
        return MakeError(ErrorCode::InvalidState, "listening.db was written by a newer version; refusing to modify it");
    }
    if (Current < SchemaVersion) {
        if (Current > 0) {
            // Backup before any migration (VACUUM INTO writes a consistent copy). The path is a
            // bound parameter: a quote in the profile path must not become SQL.
            std::filesystem::path BackupPath = DbFile;
            BackupPath += std::format(".v{}.bak", Current);
            if (!VacuumInto(H, BackupPath)) {
                YTM_LOG(LogLibrary, Warning, "listening.db pre-migration backup failed: {}", sqlite3_errmsg(H));
            }
        }
        // Each step is idempotent (IF NOT EXISTS) and the whole migration is one transaction.
        const bool bMigrated = Exec(H, "BEGIN;") && (Current >= 1 || Exec(H, SchemaV1)) && (Current >= 2 || Exec(H, SchemaV2)) &&
                               Exec(H, std::format("PRAGMA user_version={};", SchemaVersion).c_str()) && Exec(H, "COMMIT;");
        if (!bMigrated) {
            Exec(H, "ROLLBACK;");
            return MakeError(ErrorCode::IoError, "listening.db migration failed");
        }
    }

    // Crash recovery: plays that were never closed are closed now from their last checkpoint.
    Statement Recover(H, "UPDATE plays SET closed=1, closed_by='recovery' WHERE closed=0;");
    Recover.Step();
    Recorder->RecoveredOnOpen = sqlite3_changes(H);
    if (Recorder->RecoveredOnOpen > 0) {
        YTM_LOG(LogLibrary, Info, "Recovered {} unfinished plays from the last session", Recorder->RecoveredOnOpen);
    }

    Recorder->Writer = std::jthread([R = Recorder.get()](std::stop_token Token) { R->WriterLoop(Token); });
    return Recorder;
}

HistoryRecorder::~HistoryRecorder() {
    // Open() can fail before the writer thread starts; flushing then would wait forever
    // (deadlock found by the RefusesDatabaseFromANewerVersion test).
    if (Writer.joinable()) {
        Flush();
        Writer.request_stop();
        QueueCv.notify_all();
    }
}

void HistoryRecorder::Post(std::function<void()> Work) {
    {
        std::scoped_lock Lock(QueueMutex);
        Queue.push_back(std::move(Work));
    }
    QueueCv.notify_one();
}

void HistoryRecorder::Flush() {
    if (!Writer.joinable()) {
        return;
    }
    std::promise<void> Done;
    auto Future = Done.get_future();
    Post([&Done] { Done.set_value(); });
    Future.wait();
}

void HistoryRecorder::WriterLoop(const std::stop_token Token) {
    while (true) {
        std::function<void()> Work;
        {
            std::unique_lock Lock(QueueMutex);
            QueueCv.wait_for(Lock, Token, std::chrono::seconds(1), [this] { return !Queue.empty(); });
            if (Queue.empty()) {
                if (Token.stop_requested()) {
                    return;
                }
            } else {
                Work = std::move(Queue.front());
                Queue.pop_front();
            }
        }
        if (Work) {
            Work();
        }
        if (std::chrono::steady_clock::now() - LastCheckpoint >= std::chrono::seconds(15)) {
            CheckpointOpenPlays();
        }
    }
}

void HistoryRecorder::CheckpointNow() {
    Post([this] { CheckpointOpenPlays(); });
    Flush();
}

void HistoryRecorder::OnInstanceStarted(const std::string& InstanceId, const Track& Song, const PlayContext& Context) {
    if (bIncognito.load() || bPaused.load()) {
        return; // privacy: incognito / paused plays are never recorded, not even in memory
    }
    Post([this, InstanceId, Song, Context, Started = NowUtc(), Offset = LocalOffsetMinutes()] {
        Open_[InstanceId] = OpenPlay{Song, Context, Started, Offset, 0, false};
    });
}

void HistoryRecorder::OnProgress(const std::string& InstanceId, const std::int64_t RenderedMediaMsDelta) {
    if (RenderedMediaMsDelta <= 0) {
        return;
    }
    Post([this, InstanceId, RenderedMediaMsDelta] {
        if (const auto It = Open_.find(InstanceId); It != Open_.end()) {
            It->second.ListenedMs += RenderedMediaMsDelta;
        }
    });
}

void HistoryRecorder::OnEnded(const std::string& InstanceId, const PlayEndReason Reason) {
    Post([this, InstanceId, Reason] { ClosePlay(InstanceId, Reason); });
}

void HistoryRecorder::CheckpointOpenPlays() {
    LastCheckpoint = std::chrono::steady_clock::now();
    sqlite3* H = Database->Handle;
    Statement Upsert(H, R"sql(INSERT INTO plays(instance_id, video_id, started_at, utc_offset_min, listened_ms, closed, source_context, offline, jam, clock_source, app_version)
                              VALUES(?1,?2,?3,?4,?5,0,?6,?7,?8,?9,?10)
                              ON CONFLICT(instance_id) DO UPDATE SET listened_ms=excluded.listened_ms;)sql");
    for (auto& [Id, P] : Open_) {
        Upsert.Bind(1, Id).Bind(2, P.Song.VideoId).Bind(3, P.StartedAtUtc).Bind(4, static_cast<std::int64_t>(P.UtcOffsetMinutes)).Bind(5, P.ListenedMs)
            .Bind(6, P.Context.Source).Bind(7, std::int64_t{P.Context.bOffline}).Bind(8, std::int64_t{P.Context.bJam}).Bind(9, P.Context.ClockSource).Bind(10, AppVersion);
        Upsert.Step();
        Upsert.Reset();
        P.bRowWritten = true;
    }
}

void HistoryRecorder::ClosePlay(const std::string& InstanceId, const PlayEndReason Reason) {
    const auto It = Open_.find(InstanceId);
    if (It == Open_.end()) {
        return;
    }
    const OpenPlay P = It->second;
    Open_.erase(It);
    sqlite3* H = Database->Handle;

    const std::int64_t DurationMs = static_cast<std::int64_t>(P.Song.DurationSeconds) * 1000;
    const bool bCompleted = Reason == PlayEndReason::Completed || (DurationMs > 0 && P.ListenedMs * 5 >= DurationMs * 4);
    const std::int64_t SampleThreshold = DurationMs > 0 ? std::min<std::int64_t>(30'000, DurationMs / 2) : 30'000;
    const bool bSampled = !bCompleted && P.ListenedMs < SampleThreshold;
    const bool bSkipped = !bCompleted && Reason == PlayEndReason::Skipped;

    Exec(H, "BEGIN;");
    Statement Track(H, R"sql(INSERT INTO tracks(video_id, title, album_id, album, duration_ms, explicit, first_seen, last_seen) VALUES(?1,?2,?3,?4,?5,?6,?7,?7)
                             ON CONFLICT(video_id) DO UPDATE SET title=excluded.title, album_id=excluded.album_id, album=excluded.album,
                             duration_ms=excluded.duration_ms, last_seen=excluded.last_seen;)sql");
    Track.Bind(1, P.Song.VideoId).Bind(2, P.Song.Title).Bind(3, P.Song.Album.Id).Bind(4, P.Song.Album.Name).Bind(5, DurationMs)
        .Bind(6, std::int64_t{P.Song.bExplicit}).Bind(7, P.StartedAtUtc);
    Track.Step();
    int Position = 0;
    for (const ArtistRef& A : P.Song.Artists) {
        const std::string Id = A.Id.empty() ? "name:" + A.Name : A.Id; // unlinked credits keyed by name
        Statement Artist(H, "INSERT INTO artists(channel_id, name) VALUES(?1,?2) ON CONFLICT(channel_id) DO UPDATE SET name=excluded.name;");
        Artist.Bind(1, Id).Bind(2, A.Name);
        Artist.Step();
        Statement Link(H, "INSERT OR IGNORE INTO track_artists(video_id, channel_id, position) VALUES(?1,?2,?3);");
        Link.Bind(1, P.Song.VideoId).Bind(2, Id).Bind(3, std::int64_t{Position++});
        Link.Step();
    }
    Statement Play(H, R"sql(INSERT INTO plays(instance_id, video_id, started_at, utc_offset_min, listened_ms, completed, skipped, sampled, closed, closed_by,
                                              source_context, offline, jam, clock_source, app_version)
                            VALUES(?1,?2,?3,?4,?5,?6,?7,?8,1,'end',?9,?10,?11,?12,?13)
                            ON CONFLICT(instance_id) DO UPDATE SET listened_ms=excluded.listened_ms, completed=excluded.completed, skipped=excluded.skipped,
                            sampled=excluded.sampled, closed=1, closed_by='end';)sql");
    Play.Bind(1, InstanceId).Bind(2, P.Song.VideoId).Bind(3, P.StartedAtUtc).Bind(4, static_cast<std::int64_t>(P.UtcOffsetMinutes)).Bind(5, P.ListenedMs)
        .Bind(6, std::int64_t{bCompleted}).Bind(7, std::int64_t{bSkipped}).Bind(8, std::int64_t{bSampled}).Bind(9, P.Context.Source)
        .Bind(10, std::int64_t{P.Context.bOffline}).Bind(11, std::int64_t{P.Context.bJam}).Bind(12, P.Context.ClockSource).Bind(13, AppVersion);
    Play.Step();
    // Local calendar day, so "today" means the user's today across DST/travel.
    const std::int64_t Day = (P.StartedAtUtc + static_cast<std::int64_t>(P.UtcOffsetMinutes) * 60) / 86400;
    Statement Rollup(H, R"sql(INSERT INTO daily_rollups(day, video_id, listened_ms, plays) VALUES(?1,?2,?3,?4)
                              ON CONFLICT(day, video_id) DO UPDATE SET listened_ms=listened_ms+excluded.listened_ms, plays=plays+excluded.plays;)sql");
    Rollup.Bind(1, Day).Bind(2, P.Song.VideoId).Bind(3, P.ListenedMs).Bind(4, std::int64_t{bSampled ? 0 : 1});
    Rollup.Step();
    Exec(H, "COMMIT;");
}

void HistoryRecorder::SetIncognito(const bool bEnabled) { bIncognito.store(bEnabled); }
void HistoryRecorder::SetRecordingPaused(const bool bPausedIn) { bPaused.store(bPausedIn); }

bool HistoryRecorder::PurgeResidue() {
    sqlite3* H = Database->Handle;
    // Track and artist rows exist only to describe plays; once no play references them they are
    // listening history by themselves (what was played, when it was first/last seen).
    const bool bOk = Exec(H, R"sql(BEGIN;
        DELETE FROM daily_rollups WHERE video_id NOT IN (SELECT video_id FROM plays);
        DELETE FROM tracks WHERE video_id NOT IN (SELECT video_id FROM plays);
        DELETE FROM track_artists WHERE video_id NOT IN (SELECT video_id FROM tracks);
        DELETE FROM artists WHERE channel_id NOT IN (SELECT channel_id FROM track_artists);
        COMMIT;)sql");
    if (!bOk) {
        Exec(H, "ROLLBACK;");
    }
    // secure_delete zeroes freed pages; checkpoint before and after VACUUM so neither the main
    // file nor the WAL keeps the old pages.
    Exec(H, "PRAGMA secure_delete=ON; PRAGMA wal_checkpoint(TRUNCATE); VACUUM; PRAGMA wal_checkpoint(TRUNCATE);");

    // Quarantined and pre-migration copies still hold the deleted plays.
    std::error_code Ec;
    const std::wstring Base = DbPath.filename().wstring() + L".";
    std::vector<std::filesystem::path> Residue;
    FsNoThrow::ForEachEntry(DbPath.parent_path(), [&](const std::filesystem::directory_entry& Item) {
        const std::wstring Name = Item.path().filename().wstring();
        if (!Name.starts_with(Base)) {
            return;
        }
        if (Name.ends_with(L".bak") || Name.ends_with(L".corrupt") || Name.ends_with(L".corrupt-wal") || Name.ends_with(L".corrupt-shm")) {
            Residue.push_back(Item.path());
        }
    });
    for (const std::filesystem::path& Path : Residue) {
        std::filesystem::remove(Path, Ec);
    }
    if (!Residue.empty()) {
        YTM_LOG(LogLibrary, Info, "Deleted {} quarantined/backup copies of listening.db", Residue.size());
    }
    return bOk;
}

Result<void> HistoryRecorder::DeleteRange(const std::int64_t FromUtc, const std::int64_t ToUtc) {
    std::promise<bool> Done;
    auto Future = Done.get_future();
    Post([&] {
        // Open plays in the range would be re-checkpointed (and resurrected) on the next tick.
        std::erase_if(Open_, [&](const auto& Pair) { return Pair.second.StartedAtUtc >= FromUtc && Pair.second.StartedAtUtc < ToUtc; });
        const bool bOk = DeletePlaysAndRebuildRollups(
            Database->Handle, "SELECT DISTINCT (started_at + utc_offset_min*60)/86400 FROM plays WHERE started_at>=?1 AND started_at<?2;",
            "DELETE FROM plays WHERE started_at>=?1 AND started_at<?2;", [&](Statement& S) { S.Bind(1, FromUtc).Bind(2, ToUtc); });
        const bool bPurged = PurgeResidue();
        Done.set_value(bOk && bPurged);
    });
    return Future.get() ? Result<void>{} : MakeError(ErrorCode::IoError, "history delete failed");
}

Result<void> HistoryRecorder::DeletePlay(const std::string& InstanceId) {
    std::promise<bool> Done;
    auto Future = Done.get_future();
    Post([&] {
        Open_.erase(InstanceId);
        const bool bOk = DeletePlaysAndRebuildRollups(
            Database->Handle, "SELECT DISTINCT (started_at + utc_offset_min*60)/86400 FROM plays WHERE instance_id=?1;",
            "DELETE FROM plays WHERE instance_id=?1;", [&](Statement& S) { S.Bind(1, InstanceId); });
        const bool bPurged = PurgeResidue();
        Done.set_value(bOk && bPurged);
    });
    return Future.get() ? Result<void>{} : MakeError(ErrorCode::IoError, "history delete failed");
}

Result<void> HistoryRecorder::WriteBackup(const std::filesystem::path& OutFile) {
    std::promise<bool> Done;
    auto Future = Done.get_future();
    Post([&] { Done.set_value(VacuumInto(Database->Handle, OutFile)); });
    return Future.get() ? Result<void>{} : MakeError(ErrorCode::IoError, "history backup failed");
}

Result<void> HistoryRecorder::DeleteAll() {
    std::promise<bool> Done;
    auto Future = Done.get_future();
    Post([&] {
        sqlite3* H = Database->Handle;
        Open_.clear();
        // imported_history is history too. `meta` keeps the import's "done" marker, so deleting
        // everything never makes the import run again by itself.
        bool bOk = Exec(H, "BEGIN; DELETE FROM plays; DELETE FROM daily_rollups; DELETE FROM track_artists; DELETE FROM tracks; DELETE FROM artists; "
                           "DELETE FROM imported_history; COMMIT;");
        if (!bOk) {
            Exec(H, "ROLLBACK;");
        }
        bOk = PurgeResidue() && bOk;
        Done.set_value(bOk);
    });
    return Future.get() ? Result<void>{} : MakeError(ErrorCode::IoError, "history wipe failed");
}

std::vector<PlayRecord> HistoryRecorder::GetRecentPlays(const int Limit) {
    std::promise<std::vector<PlayRecord>> Done;
    auto Future = Done.get_future();
    Post([&] {
        std::vector<PlayRecord> Out;
        Statement Q(Database->Handle, R"sql(SELECT p.instance_id, p.video_id, COALESCE(t.title,''), p.started_at, p.utc_offset_min, p.listened_ms,
                                                   p.completed, p.skipped, p.sampled, p.source_context,
                                                   COALESCE(t.album_id,''), COALESCE(t.album,''), COALESCE(t.duration_ms,0), COALESCE(t.explicit,0)
                                            FROM plays p LEFT JOIN tracks t ON t.video_id=p.video_id
                                            ORDER BY p.started_at DESC, p.id DESC LIMIT ?1;)sql");
        Q.Bind(1, static_cast<std::int64_t>(std::clamp(Limit, 1, 1000)));
        // Artists per track, once per distinct video (a day of repeats shouldn't re-query).
        Statement ArtistsOf(Database->Handle, R"sql(SELECT ta.channel_id, COALESCE(a.name,'') FROM track_artists ta
                                                    LEFT JOIN artists a ON a.channel_id=ta.channel_id
                                                    WHERE ta.video_id=?1 ORDER BY ta.position;)sql");
        std::map<std::string, std::vector<ArtistRef>> Seen;
        while (Q.Step() == SQLITE_ROW) {
            PlayRecord Row{Q.Text(0), Q.Text(1), Q.Text(2), Q.Int(3), static_cast<int>(Q.Int(4)), Q.Int(5), Q.Int(6) != 0, Q.Int(7) != 0, Q.Int(8) != 0, Q.Text(9)};
            Row.AlbumId = Q.Text(10);
            Row.AlbumName = Q.Text(11);
            Row.DurationMs = Q.Int(12);
            Row.bExplicit = Q.Int(13) != 0;
            auto [It, bNew] = Seen.try_emplace(Row.VideoId);
            if (bNew && ArtistsOf.Ok()) {
                ArtistsOf.Bind(1, Row.VideoId);
                while (ArtistsOf.Step() == SQLITE_ROW) {
                    std::string Id = ArtistsOf.Text(0);
                    if (Id.starts_with("name:")) {
                        Id.clear(); // an unlinked credit, keyed by name when stored
                    }
                    It->second.push_back(ArtistRef{std::move(Id), ArtistsOf.Text(1)});
                }
                ArtistsOf.Reset();
            }
            Row.Artists = It->second;
            Out.push_back(std::move(Row));
        }
        Done.set_value(std::move(Out));
    });
    return Future.get();
}

std::int64_t HistoryRecorder::GetListenedMs(const std::int64_t FromUtc, const std::int64_t ToUtc) {
    std::promise<std::int64_t> Done;
    auto Future = Done.get_future();
    Post([&] {
        Statement Q(Database->Handle, "SELECT COALESCE(SUM(listened_ms),0) FROM plays WHERE started_at>=?1 AND started_at<?2;");
        Q.Bind(1, FromUtc).Bind(2, ToUtc);
        Done.set_value(Q.Step() == SQLITE_ROW ? Q.Int(0) : 0);
    });
    return Future.get();
}

BackfillProgress HistoryRecorder::GetBackfillProgress() {
    std::promise<BackfillProgress> Done;
    auto Future = Done.get_future();
    Post([&] {
        BackfillProgress Out;
        Statement Q(Database->Handle, "SELECT value FROM meta WHERE key=?1;");
        Q.Bind(1, std::string(BackfillMetaKey));
        if (Q.Step() == SQLITE_ROW) {
            // Our own JSON, but parsed without exceptions: a hand-edited row must not throw.
            const nlohmann::json Row = nlohmann::json::parse(Q.Text(0), nullptr, false);
            if (Row.is_object()) {
                const std::string State = Row.value("state", std::string{});
                Out.State = State == "done" ? BackfillState::Done : State == "in_progress" ? BackfillState::InProgress : BackfillState::NotStarted;
                Out.PagesFetched = Row.value("pages", 0);
                Out.RowsImported = Row.value("rows", 0);
                Out.NextContinuation = Row.value("next", std::string{});
                Out.LastBucket = Row.value("bucket", std::string{});
                Out.bHitPageCap = Row.value("capped", false);
                Out.FinishedAtUtc = Row.value("finished_at", std::int64_t{0});
            }
        }
        Done.set_value(std::move(Out));
    });
    return Future.get();
}

Result<int> HistoryRecorder::StoreImportedPage(const std::vector<ImportedHistoryEntry>& Rows, const BackfillProgress& After) {
    std::promise<int> Done;
    auto Future = Done.get_future();
    Post([&] {
        sqlite3* H = Database->Handle;
        if (!Exec(H, "BEGIN;")) {
            Done.set_value(-1);
            return;
        }
        Statement Insert(H, R"sql(INSERT OR IGNORE INTO imported_history(video_id, title, artists, album, bucket, ordinal, also_recorded, imported_at)
                                  VALUES(?1,?2,?3,?4,?5,?6,EXISTS(SELECT 1 FROM plays WHERE video_id=?1),?7);)sql");
        bool bOk = Insert.Ok();
        int Inserted = 0;
        const std::int64_t Now = NowUtc();
        for (const ImportedHistoryEntry& Row : Rows) {
            if (!bOk) {
                break;
            }
            Insert.Bind(1, Row.VideoId).Bind(2, Row.Title).Bind(3, Row.Artists).Bind(4, Row.Album).Bind(5, Row.Bucket)
                .Bind(6, static_cast<std::int64_t>(Row.Ordinal)).Bind(7, Now);
            bOk = Insert.Step() == SQLITE_DONE;
            Inserted += sqlite3_changes(H);
            Insert.Reset();
        }
        const nlohmann::json Progress = {{"state", BackfillStateName(After.State)}, {"pages", After.PagesFetched},
                                         {"rows", After.RowsImported + Inserted}, {"next", After.NextContinuation},
                                         {"bucket", After.LastBucket}, {"capped", After.bHitPageCap}, {"finished_at", After.FinishedAtUtc}};
        Statement Save(H, "INSERT INTO meta(key, value) VALUES(?1,?2) ON CONFLICT(key) DO UPDATE SET value=excluded.value;");
        Save.Bind(1, std::string(BackfillMetaKey)).Bind(2, Progress.dump());
        bOk = bOk && Save.Ok() && Save.Step() == SQLITE_DONE;
        if (!bOk) {
            Exec(H, "ROLLBACK;");
            Done.set_value(-1);
            return;
        }
        Done.set_value(Exec(H, "COMMIT;") ? Inserted : -1);
    });
    const int Inserted = Future.get();
    if (Inserted < 0) {
        return MakeError(ErrorCode::IoError, "storing imported history failed");
    }
    return Inserted;
}

std::vector<ImportedHistoryEntry> HistoryRecorder::GetImportedHistory(const int Limit) {
    std::promise<std::vector<ImportedHistoryEntry>> Done;
    auto Future = Done.get_future();
    Post([&] {
        std::vector<ImportedHistoryEntry> Out;
        Statement Q(Database->Handle, R"sql(SELECT video_id, title, artists, album, bucket, ordinal, also_recorded FROM imported_history
                                            ORDER BY ordinal ASC, id ASC LIMIT ?1;)sql");
        Q.Bind(1, static_cast<std::int64_t>(std::clamp(Limit, 1, 5000)));
        while (Q.Step() == SQLITE_ROW) {
            Out.push_back(ImportedHistoryEntry{Q.Text(0), Q.Text(1), Q.Text(2), Q.Text(3), Q.Text(4), static_cast<int>(Q.Int(5)), Q.Int(6) != 0});
        }
        Done.set_value(std::move(Out));
    });
    return Future.get();
}

Result<void> HistoryRecorder::DeleteImportedHistory() {
    std::promise<bool> Done;
    auto Future = Done.get_future();
    Post([&] {
        const bool bOk = Exec(Database->Handle, "DELETE FROM imported_history;");
        Done.set_value(PurgeResidue() && bOk);
    });
    return Future.get() ? Result<void>{} : MakeError(ErrorCode::IoError, "deleting imported history failed");
}

Result<void> HistoryRecorder::ExportJson(const std::filesystem::path& OutFile) {
    const std::vector<PlayRecord> Plays = GetRecentPlays(1000);
    nlohmann::json Rows = nlohmann::json::array();
    for (const PlayRecord& P : Plays) {
        Rows.push_back({{"video_id", P.VideoId}, {"title", P.Title}, {"started_at", P.StartedAtUtc}, {"utc_offset_min", P.UtcOffsetMinutes},
                        {"listened_ms", P.ListenedMs}, {"completed", P.bCompleted}, {"skipped", P.bSkipped}, {"sampled", P.bSampled},
                        {"source", P.SourceContext}});
    }
    // Link-safe, durable replace (SafeFs rules, M0-10).
    const std::string Text = nlohmann::json({{"format", "ytm-desktop-history-v1"}, {"plays", Rows}}).dump(2);
    if (Result<void> Written = WriteFileAtomic(OutFile, std::span(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size())); !Written) {
        return MakeError(ErrorCode::IoError, "export failed: " + Written.error().Message);
    }
    return {};
}

} // namespace unsignedhx
