#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx {
    /** @brief How a play instance ended. */
    enum class PlayEndReason : std::uint8_t { Completed, Skipped, Replaced, Stopped, Error };

    /** @brief A finished (or recovered) play, as stored. */
    struct PlayRecord {
        std::string InstanceId;
        std::string VideoId;
        std::string Title;
        std::int64_t StartedAtUtc = 0;
        int UtcOffsetMinutes = 0;
        std::int64_t ListenedMs = 0;
        bool bCompleted = false;
        bool bSkipped = false;
        bool bSampled = false;
        std::string SourceContext;
        /** Credited artists in order (from `track_artists`; empty if the track row is gone). v3, for the History page. */
        std::vector<ArtistRef> Artists;
        /** Album browse id and name as last seen (may be empty). v3. */
        std::string AlbumId;
        std::string AlbumName;
        /** Track duration as last seen (0 when unknown). v3. */
        std::int64_t DurationMs = 0;
        /** Explicit flag as last seen. v3. */
        bool bExplicit = false;
    };

    /** @brief Context recorded with each play (AI_AND_MCP §1 row flags). */
    struct PlayContext {
        std::string Source = "context"; ///< playlist/album/radio/search/ai:<client>/jam
        bool bOffline = false;
        bool bJam = false;
        std::string ClockSource = "native"; ///< native | fallback-estimated
    };

    /**
     * @brief Records what the user listens to into `listening.db` (SQLite), per the audited plan
     *        (docs/ai/AI_AND_MCP.md §1). Feeds Liner Notes and the MCP stats tools (Phase 13).
     *
     * Definition of a play:
     * - keyed by a **play-instance id** (a replay is a new play)
     * - `listened_ms` = **rendered media time** reported via Progress (crossfade overlap and
     *   ±2% rate are counted correctly by the Player's media clock)
     * - classified on close: completed (≥80% or natural end), skipped (user skip before
     *   completion), sampled (< min(30 s, 50% of duration))
     *
     * Durability and privacy:
     * - open plays are checkpointed every 15 s and closed on the next start after a crash
     *   (`closed_by = recovery`)
     * - incognito / paused recording: nothing is written for those plays
     * - deletes (one play, a range, everything) leave no residue: the plays, their rollups,
     *   track/artist rows no remaining play references, and matching in-memory open plays
     *   (`Open_`, which would otherwise be re-checkpointed) are removed; then WAL checkpoint +
     *   VACUUM + checkpoint with `secure_delete=ON`, and the quarantined (`.corrupt`) and
     *   pre-migration backup (`.v<N>.bak`) copies are deleted because they still hold old plays
     * - the database path goes to SQLite as UTF-8 (`u8string`), and the backup path is bound as a
     *   parameter of `VACUUM INTO ?`, never spliced into SQL
     *
     * All SQLite work happens on one writer thread. Calls enqueue and return immediately, so
     * the playback controller never blocks on disk.
     */
    class HistoryRecorder {
    public:
        /**
         * @brief Opens (creating/migrating) the database. Corrupt databases are quarantined and
         *        replaced. OutRecovered/OutQuarantined report what happened (shown to the user).
         */
        static Result<std::unique_ptr<HistoryRecorder>> Open(const std::filesystem::path& DbFile, std::string AppVersion);
        ~HistoryRecorder();

        HistoryRecorder(const HistoryRecorder&) = delete;
        HistoryRecorder& operator=(const HistoryRecorder&) = delete;

        // --- Event intake (cheap, non-blocking) ---
        void OnInstanceStarted(const std::string& InstanceId, const Track& Song, const PlayContext& Context);
        void OnProgress(const std::string& InstanceId, std::int64_t RenderedMediaMsDelta);
        void OnEnded(const std::string& InstanceId, PlayEndReason Reason);

        // --- Privacy controls ---
        void SetIncognito(bool bEnabled);
        void SetRecordingPaused(bool bPaused);
        /**
         * @brief Deletes plays started in [FromUtc, ToUtc), fixes rollups, purges orphans and residue copies.
         * @param FromUtc Inclusive start, Unix seconds.
         * @param ToUtc Exclusive end, Unix seconds.
         */
        Result<void> DeleteRange(std::int64_t FromUtc, std::int64_t ToUtc);
        /**
         * @brief Deletes one play (stored or still open), fixes its day's rollup, purges orphans and residue copies.
         * @param InstanceId The play-instance id.
         */
        Result<void> DeletePlay(const std::string& InstanceId);
        /** @brief Wipes all history, including quarantined and backup copies of the database. */
        Result<void> DeleteAll();
        Result<void> ExportJson(const std::filesystem::path& OutFile);
        /**
         * @brief Consistent copy of the database (`VACUUM INTO ?`, path bound as UTF-8; the target must not exist).
         * @param OutFile Destination file.
         */
        Result<void> WriteBackup(const std::filesystem::path& OutFile);

        // --- Queries (run on the writer thread, blocking the caller) ---
        std::vector<PlayRecord> GetRecentPlays(int Limit);
        /** @brief Total listened ms in [FromUtc, ToUtc), from rollups. */
        std::int64_t GetListenedMs(std::int64_t FromUtc, std::int64_t ToUtc);

        /** @brief Plays recovered from a crash at Open(). */
        int GetRecoveredOnOpen() const { return RecoveredOnOpen; }
        /** @brief True if Open() found a corrupt database and replaced it (the UI must tell the user). */
        bool WasQuarantinedOnOpen() const { return bQuarantinedOnOpen; }

        /** @brief Blocks until all queued writes are applied (tests, shutdown). */
        void Flush();

        /** @brief Test hook: forces an immediate checkpoint of open plays. */
        void CheckpointNow();

    private:
        HistoryRecorder() = default;
        void Post(std::function<void()> Work);
        void WriterLoop(std::stop_token Token);
        void ClosePlay(const std::string& InstanceId, PlayEndReason Reason);
        void CheckpointOpenPlays();
        /** Writer thread: removes orphan rows, compacts, and deletes `.corrupt`/`.bak` copies. */
        bool PurgeResidue();

        struct OpenPlay {
            Track Song;
            PlayContext Context;
            std::int64_t StartedAtUtc = 0;
            int UtcOffsetMinutes = 0;
            std::int64_t ListenedMs = 0;
            bool bRowWritten = false;
        };

        struct Db;
        std::unique_ptr<Db> Database;
        /** listening.db location (its siblings hold the `.corrupt`/`.bak` copies). */
        std::filesystem::path DbPath;
        std::string AppVersion;
        int RecoveredOnOpen = 0;
        bool bQuarantinedOnOpen = false;

        std::mutex QueueMutex;
        std::condition_variable_any QueueCv;
        std::deque<std::function<void()>> Queue;
        std::map<std::string, OpenPlay> Open_; ///< writer-thread only
        std::atomic<bool> bIncognito{false};
        std::atomic<bool> bPaused{false};
        std::chrono::steady_clock::time_point LastCheckpoint = std::chrono::steady_clock::now();
        std::jthread Writer;
    };
} // namespace unsignedhx
