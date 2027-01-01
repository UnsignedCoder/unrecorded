#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <stop_token>
#include <thread>
#include <vector>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Library/LibraryCache.h"

namespace unsignedhx {
    /** @brief Why a full library sync runs (plan 5.2.4, ADR-0170). */
    enum class SyncTrigger : std::uint8_t {
        /** F5, the library page's Sync button, Settings. */
        Manual,
        /** The login window finished and a new session is stored. */
        SignIn,
        /** The user switched account or brand account, or the engine fell back to another identity. */
        AccountSwitch,
        /** Started with a session but no usable library cache for the identity. */
        FirstStart,
        /** Started with a cache older than the periodic interval. */
        Startup,
        /** The periodic interval (`library.sync_interval_minutes`) elapsed. */
        Periodic,
        /** The app came back to the foreground after being away for a while. */
        FocusRegained,
    };

    /** @brief Stable lower-case name of a trigger ("sign-in", "focus", ...), for logs and the UI. */
    const char* ToString(SyncTrigger Trigger);

    /** @brief True if the user is waiting on this sync (its failure is worth telling them). */
    bool IsUserFacing(SyncTrigger Trigger);

    /**
     * @brief Decides when the library syncs, and runs every sync job on one worker (ADR-0170).
     *
     * Two kinds of job, run strictly one after another so the account never sees two syncs at
     * once (CONTRIBUTING.md rule 6; every request inside also goes through the RateLimiter):
     * - **Full syncs** (SyncService::RunOnce, incremental per 5.2.3) for a SyncTrigger. Requests
     *   coalesce: one pending full sync at most. A sign-in or account switch while a sync runs
     *   queues one more (the running one belongs to the old session or identity); any other
     *   request while one runs just waits for that one.
     * - **Targeted refreshes** (SyncService::RefreshTarget) after a local mutation. Each target is
     *   debounced (Timing::MutationDebounce after the last edit, at most Timing::MutationMaxWait
     *   after the first), so a burst of edits to one playlist costs one refresh. A full sync that
     *   starts after an edit makes that edit's refresh unnecessary, so it is dropped.
     *
     * Time-based triggers: Periodic every PeriodicInterval (0 = manual only) counted from the
     * last full sync; FocusRegained when the app becomes active after at least Timing::FocusAway
     * in the background and Timing::AutoMinGap since the last sync (debounced by FocusDebounce);
     * Startup when the cache is older than the interval. Automatic triggers stay off when the
     * interval is 0; sign-in, account switch and a missing cache always sync.
     *
     * Nothing runs without a session (Hooks::HasSession is checked when a job starts).
     *
     * @note Thread-safe. Hooks run on the worker thread (or the RunDue caller in tests) and must
     *       not call back into the scheduler synchronously.
     */
    class LibrarySyncScheduler {
    public:
        using Clock = std::chrono::steady_clock;
        using DoneFn = std::function<void(Result<int>)>;

        /** @brief Delays and gaps. Defaults are the app's; tests shrink them. */
        struct Timing {
            /** Quiet time after the last edit to a target before it is re-fetched. */
            std::chrono::milliseconds MutationDebounce{3'000};
            /** A target edited continuously is still re-fetched this long after its first edit. */
            std::chrono::milliseconds MutationMaxWait{15'000};
            /** The app must have been in the background at least this long for a focus sync. */
            std::chrono::milliseconds FocusAway{std::chrono::minutes{5}};
            /** Wait after becoming active (a quick alt-tab back out costs nothing extra). */
            std::chrono::milliseconds FocusDebounce{2'000};
            /** Minimum time between the end of a sync and an automatic (focus) one. */
            std::chrono::milliseconds AutoMinGap{std::chrono::minutes{5}};
        };

        /** @brief What the scheduler needs from the engine. */
        struct Hooks {
            /** A session is loaded (nothing runs without one). Required. */
            std::function<bool()> HasSession;
            /** The clock; defaults to steady_clock::now (tests step a fake one). */
            std::function<Clock::time_point()> Now;
            /** Progress of a full sync. */
            std::function<void(SyncTrigger, const SyncProgress&)> OnProgress;
            /** A full sync finished (or failed). */
            std::function<void(SyncTrigger, const Result<int>&)> OnFinished;
            /** A targeted refresh finished (or failed). */
            std::function<void(const LibraryTarget&, const Result<RefreshOutcome>&)> OnRefreshed;
        };

        // Two constructors, not a `Timing InTiming = {}` default: Clang rejects a nested struct
        // with default member initialisers as a default argument inside its enclosing class.
        LibrarySyncScheduler(SyncService& InSync, Hooks InHooks);
        LibrarySyncScheduler(SyncService& InSync, Hooks InHooks, Timing InTiming);
        /** @brief Stops the worker (a running sync is cancelled at its next request). */
        ~LibrarySyncScheduler();

        LibrarySyncScheduler(const LibrarySyncScheduler&) = delete;
        LibrarySyncScheduler& operator=(const LibrarySyncScheduler&) = delete;

        // --- Lifecycle ---
        /** @brief Starts the worker thread. Without it, nothing runs unless RunDue is called (tests). */
        void Start();
        /** @brief Stops and joins the worker. */
        void Stop();

        // --- Triggers ---
        /**
         * @brief Asks for a full sync now (coalesced, see the class comment).
         * @param Done Called with the result of the sync that covers this request (NotSignedIn without a session).
         */
        void RequestFullSync(SyncTrigger Trigger, DoneFn Done = {});
        /**
         * @brief The engine started: syncs at once without a usable cache (FirstStart), or when the
         *        cache is older than the periodic interval (Startup).
         * @param bHasCache A library was loaded from disk.
         * @param CacheAge How old that library is (now minus its fetched_at).
         */
        void OnEngineStarted(bool bHasCache, std::chrono::seconds CacheAge);
        /** @brief Local edits to these targets just succeeded: re-fetch each once, debounced. */
        void NoteLocalChange(const std::vector<LibraryTarget>& Targets);
        /** @brief The app went to the background (false) or came back (true). */
        void SetAppActive(bool bActive);
        /** @brief Periodic interval; 0 turns periodic, focus and stale-startup syncs off. */
        void SetPeriodicInterval(std::chrono::minutes Interval);
        /**
         * @brief v24: false = no automatic syncs (periodic, focus, stale cache at startup): Android's
         *        Data Saver on mobile data. One that came due meanwhile runs when this turns true.
         *        What the user asks for, a sign-in and a missing cache still sync.
         */
        void SetAutomaticAllowed(bool bAllowed);
        /** @brief Forgets pending targeted refreshes (they belong to the previous identity or session). */
        void DropPendingRefreshes();

        // --- State ---
        /** @brief A full sync is running. */
        bool IsSyncing() const;
        /** @brief The trigger of the running full sync, if any. */
        std::optional<SyncTrigger> GetRunningTrigger() const;
        /** @brief Targeted refreshes waiting. */
        std::size_t GetPendingRefreshCount() const;
        /** @brief A full sync is waiting (not yet started). */
        std::optional<SyncTrigger> GetPendingFullSync() const;
        /** @brief When the next job is due (nullopt = nothing scheduled). */
        std::optional<Clock::time_point> GetNextDue() const;

        /**
         * @brief Runs every job due now, one after another, on the caller's thread. The worker
         *        thread calls this; tests call it directly with a stepped clock.
         * @return The number of jobs run.
         */
        int RunDue(const std::stop_token& Token);

    private:
        /** A full sync waiting to start. */
        struct FullRequest {
            SyncTrigger Trigger = SyncTrigger::Manual;
            Clock::time_point DueAt;
            std::vector<DoneFn> Dones;
        };
        /** A targeted refresh waiting for its debounce. */
        struct PendingRefresh {
            Clock::time_point FirstAt;
            Clock::time_point LastAt;
            Clock::time_point DueAt;
        };

        Clock::time_point Now() const;
        /** Queues (or merges into) the pending full sync. Caller holds Mutex. */
        void QueueFullLocked(SyncTrigger Trigger, Clock::time_point DueAt, DoneFn Done);
        /** Earliest due time. Caller holds Mutex. */
        std::optional<Clock::time_point> NextDueLocked() const;
        /** Worker body. */
        void WorkerLoop(const std::stop_token& Token);
        /** Wakes the worker to recompute its wait. */
        void Poke();

        /** Runs the syncs. */
        SyncService& Sync;
        /** Engine callbacks. */
        Hooks Callbacks;
        /** Delays. */
        Timing Delays;

        /** Guards everything below. */
        mutable std::mutex Mutex;
        /** Wakes the worker (a new job, a changed interval, stop). */
        std::condition_variable_any WakeUp;
        /** Set by Poke, cleared by the worker. */
        bool bPoked = false;
        /** At most one waiting full sync. */
        std::optional<FullRequest> PendingFull;
        /** Waiting targeted refreshes, by target. */
        std::map<LibraryTarget, PendingRefresh> Pending;
        /** Periodic interval (0 = off). */
        std::chrono::minutes PeriodicInterval{60};
        /** When the periodic sync is next due. */
        Clock::time_point NextPeriodicAt;
        /** SetAutomaticAllowed. */
        bool bAutomaticAllowed = true;
        /** An automatic sync came due while they were off. */
        bool bAutomaticMissed = false;
        /** When the last full sync ended (set even if it failed, so failures don't hammer). */
        std::optional<Clock::time_point> LastSyncEnd;
        /** When the app went to the background (nullopt = active). */
        std::optional<Clock::time_point> InactiveSince;
        /** A full sync is running. */
        bool bRunning = false;
        /** Its trigger. */
        SyncTrigger RunningTrigger = SyncTrigger::Manual;
        /** Callers that asked while it ran and are served by it. */
        std::vector<DoneFn> RunningDones;

        /** Last: joined first, before anything it uses goes away. */
        std::jthread Worker;
    };
} // namespace unsignedhx
