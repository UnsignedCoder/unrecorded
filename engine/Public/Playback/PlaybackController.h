#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "engine/Public/Playback/BackendPolicy.h"
#include "engine/Public/Playback/PlaybackBackend.h"
#include "engine/Public/Playback/TrackTransition.h"
#include "engine/Public/Queue/QueueModel.h"
#include "engine/Public/Stream/StreamSource.h"

namespace unsignedhx {
    class AudioCacheManager;
    class PlaybackReporter;

    /** @brief What the UI shows about playback right now. */
    struct PlaybackSnapshot {
        /** The current queue item, if any. */
        std::optional<QueueItem> Current;
        /** Backend state (Idle when nothing is loaded). */
        PlayerState State = PlayerState::Idle;
        /** Position in the current track. */
        std::chrono::milliseconds Position{0};
        /** Length of the current track. */
        std::chrono::milliseconds Duration{0};
        /** "native", "fallback" or "cache" (native playing from the encrypted cache). */
        std::string Source;
        /** The fallback is playing an ad. */
        bool bAd = false;
        /** Network state (offline mode greys out uncached tracks, 5.7.3). */
        bool bOnline = true;
        /** Last load error shown to the user (empty if none). */
        std::string LastError;
        /** Code of LastError (None if none). v3: the UI tells "not available in your region" (Unplayable, RegionRestricted) from other failures. */
        ErrorCode LastErrorCode = ErrorCode::None;
        /** Video id LastError is about (empty if none). v3. */
        std::string LastErrorVideoId;
        /**
         * Tracks this session that YouTube refused as Unplayable or RegionRestricted, oldest first
         * (at most MaxUnavailableIds). v3: rows show "not available in your region". Skipped
         * tracks clear LastError once the next one plays, so this list is how the UI learns of them.
         */
        std::vector<std::string> UnavailableVideoIds;
        /** Cap of UnavailableVideoIds (the oldest id is dropped first). */
        static constexpr std::size_t MaxUnavailableIds = 256;
        /** Downloaded parts of the track as [start, end) fractions of its length (IPlaybackBackend::GetBufferedRanges). v3. */
        std::vector<std::pair<double, double>> BufferedRanges;
    };

    /** @brief Why a play instance closed (maps to HistoryRecorder's PlayEndReason). */
    enum class InstanceEndReason : std::uint8_t {
        /** Played to the end. */
        Completed,
        /** The user moved to another track. */
        Skipped,
        /** Something else replaced it (queue replaced, controller shut down). */
        Replaced,
        /** The user stopped playback. */
        Stopped,
        /** The backend failed mid-track. */
        Error,
    };

    /**
     * @brief One play of one track, as the history, AI and Jam features see it
     *        (ENGINE_API.md: PlaybackInstance* events; AI_AND_MCP.md §5).
     *
     * Every play, replay or repeat-one gets a new InstanceId. Progress is media time actually
     * rendered while playing (the Player's sample clock), never wall time and never a seek.
     */
    struct PlaybackInstanceEvent {
        enum class Kind : std::uint8_t { Started, Progress, Paused, Resumed, Seeked, Ended };
        /** What happened. */
        Kind Type = Kind::Started;
        /** 16-character random id of this play. */
        std::string InstanceId;
        /** The item being played (Started only). */
        std::optional<QueueItem> Item;
        /** "native", "fallback" or "cache" (Started only). */
        std::string Source;
        /** Position when the event happened. */
        std::int64_t MediaMs = 0;
        /** Progress: rendered media time since the previous Progress. */
        std::int64_t DeltaMs = 0;
        /** Seeked: from/to positions, and whether the user did it. */
        std::int64_t FromMs = 0;
        std::int64_t ToMs = 0;
        bool bByUser = false;
        /** Ended: why. */
        InstanceEndReason Reason = InstanceEndReason::Completed;
    };

    /**
     * @brief Ties the queue, the two backends, the audio cache, prefetch and play reporting together.
     *
     * Every operation runs on one owned worker thread, in order. Public methods only queue a
     * command, so the GUI thread never blocks. Play requests (PlayCurrent, PlayIndex, Next,
     * Previous) also move the queue and publish the requested item as Loading before they
     * return, and only the newest request is loaded (ADR-0039). Per track:
     * 1. **Cached?** Play it from the encrypted cache through the native backend (works offline, 5.7.2).
     * 2. **Offline and not cached?** Skip it and try the next playable track (5.7.3).
     * 3. Otherwise use the startup choice (native or fallback, `BackendDecision`). A native
     *    failure that YouTube's own player could handle (`ShouldRetryOnFallback`) retries on the fallback.
     * 4. Native plays are reported (PlaybackReporter). A once-a-second tick feeds it and
     *    publishes the snapshot.
     * 5. When a track ends, advance the queue (repeat- and shuffle-aware via QueueModel).
     * 6. Gapless / crossfade (ADR-0247): near the end of a native track (PreloadLead), the queue's
     *    next item (QueueModel::PeekNext) is resolved on a third thread and queued in the native
     *    player, which starts it gaplessly or crossfaded. When it becomes audible the finished play
     *    closes as Completed at the hand-over position, the queue moves to it (AdvanceTo) and a new
     *    play starts, without a Loading state in between. PlanTransition says when this applies;
     *    in every other case (fallback, Jam, settings off, resolve failure) step 5 happens instead.
     *
     * Prefetch (5.6.2) runs on a second, low-priority thread: the next PrefetchCount upcoming
     * tracks that aren't cached are downloaded whole and sealed into the cache. A queue edit
     * re-plans and cancels a now-unneeded download. Tracks that failed are not retried this session.
     *
     * @note The queue is shared with the UI (QueueModel is thread-safe). The controller watches
     *       its revision to re-plan prefetch.
     * @see docs/engine/QUEUE_AND_RADIO.md, docs/engine/CACHE_AND_ENCRYPTION.md
     */
    class PlaybackController {
    public:
        /** Downloads a whole track (normally DownloadStream). */
        using DownloadFn = std::function<Result<DownloadedTrack>(const std::string& VideoId, const std::stop_token& Token)>;

        /** @brief What the controller plays with. Everything but Native is optional. */
        struct Dependencies {
            /** The native backend (required). */
            IPlaybackBackend* Native = nullptr;
            /** Creates/returns the fallback on first use; may return nullptr. */
            std::function<IPlaybackBackend*()> GetFallback;
            /** Startup decision (ChooseBackend). */
            BackendChoice Choice = BackendChoice::Native;
            /** Encrypted audio cache; null disables cache playback and prefetch. */
            AudioCacheManager* Cache = nullptr;
            /** Play reporting for native plays; may be null. */
            PlaybackReporter* Reporter = nullptr;
            /**
             * Stats URLs for a cached play (StreamResolver::FetchTracking), so plays from the
             * cache reach YouTube Music history too; null or offline = cached plays go unreported.
             */
            std::function<Result<PlaybackTracking>(const std::string& VideoId)> FetchTracking;
            /** Network state; defaults to always online. */
            std::function<bool()> IsOnline;
            /** Whole-track download for prefetch; null disables prefetch. */
            DownloadFn Download;
            /** How many upcoming tracks to keep cached ahead. */
            int PrefetchCount = 2;
            /** Play-instance events (history, AI, Jam), on the worker thread; may be null. */
            std::function<void(const PlaybackInstanceEvent&)> OnInstance;
        };

        PlaybackController(QueueModel& InQueue, Dependencies InDeps);
        ~PlaybackController();

        PlaybackController(const PlaybackController&) = delete;
        PlaybackController& operator=(const PlaybackController&) = delete;

        // --- Commands (queued, return immediately) ---
        /** @brief Loads and plays the queue's current item. */
        void PlayCurrent();
        /** @brief Jumps to a queue index and plays it. */
        void PlayIndex(std::size_t Index);
        /** @brief Next track (respects repeat/shuffle). */
        void Next();
        /** @brief Restarts the track if more than 3 s in, else goes to the previous one. */
        void Previous();
        /** @brief Pause/resume. */
        void TogglePause();
        /** @brief Seeks within the current track. */
        void Seek(std::chrono::milliseconds Position);
        /** @brief Stops playback (the queue is kept). */
        void Stop();
        /**
         * @brief v16: shows the queue's current item as paused at Position without loading
         *        anything (the last song after a restart): no stream is resolved and no play is
         *        reported. TogglePause / SetPaused(false) then load it from Position, Seek moves
         *        the cued position, and any other load or Stop drops the cue. Ignored while
         *        something is loaded or loading.
         */
        void Cue(std::chrono::milliseconds Position);
        /** @brief v18: drops a cued song (another device of the Connect group is playing); a loaded track is untouched. */
        void DropCue();
        /** @brief Volume for both backends, 0..1. */
        void SetVolume(float Linear);
        /**
         * @brief A gain on top of the volume, 0..1 (1 = none): the Unrecorded Connect handoff fades the
         *        sending device out with it while the user's volume stays what it was. v18.
         */
        void SetFadeGain(float Gain);
        /**
         * @brief Audio-focus ducking (Android, ADR-0254, ADR-0332): an amplitude factor on top of the
         *        volume, the handoff fade and the sleep fade, 0..1 (1 = none; NaN = none). Kept
         *        across loads. v23.
         */
        void SetDuckGain(float Gain);
        /** @brief The duck last set (1 = none). Thread-safe. v23. */
        float GetDuckGain() const { return DuckGainValue.load(); }
        /**
         * @brief The sleep timer's fade, 0..1 (1 = none), on top of the volume and the handoff
         *        fade. v22 (SleepTimer, ADR-0344).
         */
        void SetSleepGain(float Gain);
        /**
         * @brief v22 sleep timer "end of track" (ADR-0345): when the current track ends naturally,
         *        don't play the next one. The finished play closes as Completed, playback stops and
         *        the queue's next item is cued at 0 (TogglePause plays it), or nothing shows at the
         *        end of the queue. Gapless and crossfade are off while it is set, so the next track
         *        is never queued. One-shot: it clears itself when it fires, then the callback runs.
         */
        void SetStopAfterTrack(bool bEnabled);
        /** @brief True while SetStopAfterTrack(true) is waiting for the track to end. */
        bool IsStopAfterTrack() const { return bStopAfterTrack.load(); }
        /** @brief Called on the worker after a stop-after-track fired (the sleep timer ends then). */
        void SetStoppedAfterTrackCallback(std::function<void()> Callback);
        /**
         * @brief v22 network policy (ADR-0342): false = no prefetch. The plan empties and a
         *        download in flight is cancelled (not counted as failed); true re-plans.
         */
        void SetPrefetchAllowed(bool bAllowed);
        /** @brief The last SetPrefetchAllowed (true by default). */
        bool IsPrefetchAllowed() const { return bPrefetchAllowed.load(); }
        /** @brief Switches the backend used for the next load (startup decision finished, canary changed). */
        void SetBackendChoice(BackendChoice Choice);
        /** @brief Output device of the native backend (empty = system default); switches mid-track. v3. */
        void SetOutputDevice(std::string DeviceId);
        /**
         * @brief "AI sessions don't train my recommendations" (AI_AND_MCP M12, plan 13.6). v9.
         *
         * Off (the default): plays of queue items whose Source starts with `ai:` are not reported
         * to YouTube Music (no playback/watchtime pings), so they don't feed recommendations. They
         * are still recorded locally. On: reported like any other play.
         * @note The WebView2 fallback player reports for itself; that path can't be suppressed.
         */
        void SetReportAiPlays(bool bReport) { bReportAiPlays.store(bReport); }
        /**
         * @brief Gapless playback (ADR-0247): with crossfade 0, the next track starts at the sample
         *        after the current one ends. Off (and crossfade 0): tracks switch the ordinary way.
         */
        void SetGapless(bool bEnabled);
        /**
         * @brief Crossfade length the controller plans with (0..12 s); the native player must be
         *        given the same length (Player::SetCrossfade), which does the mixing.
         */
        void SetCrossfade(std::chrono::milliseconds Length);
        /** @brief What the controller decided about the next track at its last check (tests, diagnostics). */
        TransitionPlan GetTransitionPlan() const { return LastPlan.load(); }

        // --- Jam (v8, plan 10.6) ---
        /**
         * @brief Loads the queue's current item at StartPosition, optionally without starting
         *        output (a Jam scheduled start: SetPaused(false) starts it). An unplayable item is
         *        NOT skipped: the error shows in the snapshot and playback stays idle.
         */
        void LoadCurrent(std::chrono::milliseconds StartPosition, bool bStartPaused);
        /** @brief Explicit, idempotent pause/resume (TogglePause toggles). */
        void SetPaused(bool bPaused);
        /** @brief Playback rate for drift correction (native backend only, clamped to 0.9..1.1; the Jam uses ±2%). Kept across loads. */
        void SetPlaybackRate(double Rate);
        /** @brief The rate last set (1.0 by default). */
        double GetPlaybackRate() const { return PlaybackRate.load(); }
        /**
         * @brief False: a track that ends doesn't advance the queue (the Jam room decides what plays
         *        next). Also turns gapless and crossfade off: a queued next track is dropped.
         */
        void SetAutoAdvance(bool bEnabled);
        /** @brief True if the active backend can change rate (native); false on the fallback (Jam hard-seek-only, 10.6.7). */
        bool SupportsRateControl() const { return bActiveRateControl.load(); }

        /**
         * @brief Lets go of the fallback backend so its owner can destroy it (sign-out).
         *
         * Runs on the worker after every queued command: if the fallback is playing, its play
         * instance closes as Stopped and it is stopped; its state callback is removed and the
         * controller forgets the pointer. The next AcquireFallback asks GetFallback again.
         *
         * @warning Blocks until done. Never call it from the controller's own callbacks
         *          (OnInstance, change callback): that is the worker thread and would deadlock.
         */
        void DetachFallback();

        // --- Queries (thread-safe) ---
        /** @brief Current snapshot. */
        PlaybackSnapshot GetSnapshot() const;
        /**
         * @brief Position of the current track, read live for per-frame consumers (lyrics, 8.3.1).
         *
         * While the native backend plays, this is the audio sample clock itself (Player's atomics:
         * frames rendered since the last seek), so it moves every audio period instead of with the
         * ~1 Hz snapshot tick. Otherwise (fallback, loading, idle) it is the last published
         * position. Lock-free: any thread, never blocks.
         */
        std::chrono::milliseconds GetLivePosition() const;
        /**
         * @brief True while the native backend plays the current track (its Player clock and audio
         *        tap belong to the track on screen); false on the fallback, while loading or idle.
         *        Lock-free, any thread. v12 (visualizer).
         */
        bool IsNativeLive() const { return bLiveNative.load(); }
        /**
         * @brief Called after every change and on each tick: on the worker thread, except the
         *        "now loading" snapshot of PlayCurrent/PlayIndex/Next/Previous, which is delivered on
         *        the caller's thread before the call returns. Deliveries never overlap or reorder.
         */
        void SetChangeCallback(std::function<void(const PlaybackSnapshot&)> Callback);
        /** @brief True if the track can play now: online, or cached (offline UX, 5.7.3). */
        bool IsPlayable(const std::string& VideoId) const;
        /** @brief Blocks until every queued command ran and prefetch is idle (tests). */
        void WaitIdle();

    private:
        void Post(std::function<void()> Command);
        /** Blocks until the command queue is drained (destructor). */
        void WaitForCommands();
        void WorkerLoop(std::stop_token Token);
        void PrefetchLoop(std::stop_token Token);
        /**
         * Any thread: starts a new load request for Item (already the queue's current item).
         * Publishes it as Loading at once, then queues the load; a newer request supersedes it.
         */
        /** How one load starts (the Jam's scheduled starts). */
        struct LoadOptions {
            /** Seek here right after loading. */
            std::chrono::milliseconds StartAt{0};
            /** Don't start output. */
            bool bStartPaused = false;
        };
        void BeginLoad(std::optional<QueueItem> Item, int SkipsLeft, LoadOptions Options); // no `= {}`: Clang rejects it for a nested struct with initialisers
        /**
         * Any thread: new load generation; the snapshot shows Item as Loading (or idle without
         * one) and the change callback runs on the calling thread.
         * @return The new generation.
         */
        std::uint64_t PublishPending(const std::optional<QueueItem>& Item);
        /**
         * Worker: loads Item (with fallbacks) and plays it; skips unplayable items. Gives up
         * quietly once Generation is no longer the newest request.
         */
        void LoadAndPlay(std::optional<QueueItem> Item, int SkipsLeft, std::uint64_t Generation, LoadOptions Options);
        /** Worker: called when the active backend reports Ended. */
        void OnTrackEnded();
        /** Worker: refresh the snapshot and notify. */
        void Publish();
        /** Worker: feed the reporter. */
        void Tick();
        /** Recomputes the prefetch plan from the queue. */
        void PlanPrefetch();
        bool IsOnlineNow() const;
        /** Worker: the fallback, with our state callback attached on first use. */
        IPlaybackBackend* AcquireFallback();
        /** Worker: closes the current play's report. */
        void EndReporting();
        /** Worker: emits an instance event (no-op without OnInstance). */
        void EmitInstance(PlaybackInstanceEvent Event);
        /** Worker: counts rendered media time and detects pause/resume/seek. */
        void TrackInstance();
        /** Worker: closes the open instance, if any, with Reason. */
        void CloseInstance(InstanceEndReason Reason);
        /** Worker: closes the open instance as Completed at Position (the previous track's clock at a hand-over). */
        void CloseInstanceAt(std::chrono::milliseconds Position);
        /** Worker: opens a play instance for Item (Started event). */
        void OpenInstance(const QueueItem& Item);

        // --- Gapless / crossfade (ADR-0247) ---
        /** Worker: pre-loads the next track if PlanTransition says so; drops a stale one. */
        void PlanNextTransition();
        /** Worker: drops the prepared or queued next track. @return False if its transition already started. */
        bool CancelTransition();
        /** Worker: the preload thread finished job Serial. */
        void OnPreloaded(std::uint64_t Serial, std::shared_ptr<Result<std::unique_ptr<PreparedTrack>>> Prepared);
        /** Worker: the queued track became audible. */
        void OnTrackChanged();
        void PreloadLoop(std::stop_token Token);

        /** The next track being prepared or queued (worker thread only). */
        struct TransitionState {
            enum class Phase : std::uint8_t { None, Resolving, Queued, Failed };
            Phase Step = Phase::None;
            /** Job id: a stale result is dropped. */
            std::uint64_t Serial = 0;
            /** The load generation it follows. */
            std::uint64_t Generation = 0;
            /** The queue item it plays. */
            std::uint64_t ItemId = 0;
            std::optional<QueueItem> Item;
            bool bFromCache = false;
            std::optional<PlaybackTracking> Tracking;
        };
        TransitionState Transition;
        std::uint64_t TransitionSerial = 0;
        /** A preload for the preload thread (guarded by Mutex). */
        struct PreloadJob {
            std::uint64_t Serial = 0;
            std::string VideoId;
            bool bCached = false;
            bool bFetchTracking = false;
        };
        std::optional<PreloadJob> PendingPreload;
        /** The preload thread is resolving a job (guarded by Mutex; WaitIdle waits for it). */
        bool bPreloadBusy = false;
        std::condition_variable_any PreloadCv;
        std::atomic<bool> bGapless{true};
        std::atomic<long long> CrossfadeMs{0};
        std::atomic<TransitionPlan> LastPlan{TransitionPlan::Disabled};

        QueueModel& Queue;
        Dependencies Deps;
        /** Backend playing the current track (worker thread only). */
        IPlaybackBackend* Active = nullptr;
        /** The current item came from the cache. */
        bool bFromCache = false;
        /** The current play is being reported. */
        bool bReporting = false;
        /** Ended was already handled for the current load (backends may report it twice). */
        bool bEndHandled = false;
        /** Fallback whose state callback points at us. */
        IPlaybackBackend* FallbackHooked = nullptr;
        // --- Current play instance (worker thread only) ---
        std::string InstanceId;
        std::chrono::milliseconds InstancePosition{0};
        bool bInstancePlaying = false;
        /** Reason the next LoadAndPlay closes the current instance with. */
        InstanceEndReason PendingCloseReason = InstanceEndReason::Skipped;
        float Volume = 1.0f;
        /** Connect handoff fade (worker thread only). */
        float FadeGain = 1.0f;
        /** Audio-focus duck (worker thread only); DuckGainValue mirrors it for GetDuckGain. */
        float DuckGain = 1.0f;
        std::atomic<float> DuckGainValue{1.0f};
        /** Sleep timer fade (worker thread only). */
        float SleepGain = 1.0f;
        /** Worker: what the active backend's SetVolume gets (volume x handoff fade x sleep fade x duck). */
        float OutputVolume() const;
        /** Worker: the stop-after-track fired at a natural end. */
        void StopAfterTrack();
        /** See SetStopAfterTrack. */
        std::atomic<bool> bStopAfterTrack{false};
        /** See SetPrefetchAllowed. */
        std::atomic<bool> bPrefetchAllowed{true};
        /** Guarded by Mutex. */
        std::function<void()> OnStoppedAfterTrack;

        // --- Worker queue ---
        mutable std::mutex Mutex;
        std::condition_variable_any Cv;
        std::condition_variable_any IdleCv;
        std::deque<std::function<void()>> Commands;
        bool bBusy = false;
        PlaybackSnapshot Snapshot;
        std::function<void(const PlaybackSnapshot&)> OnChange;
        /** True while the native backend is the active, loaded one (set under Mutex, read lock-free). */
        std::atomic<bool> bLiveNative{false};
        /** Report AI-queued plays to YouTube Music (SetReportAiPlays); false by default. */
        std::atomic<bool> bReportAiPlays{false};
        /** Last published position in ms, for GetLivePosition when the native clock isn't live. */
        std::atomic<long long> LivePositionMs{0};
        /** Rate applied to the native backend (SetPlaybackRate). */
        std::atomic<double> PlaybackRate{1.0};
        /** Advance the queue when a track ends (off during a Jam). */
        std::atomic<bool> bAutoAdvance{true};
        /** The active backend supports rate control (set by the worker on load). */
        std::atomic<bool> bActiveRateControl{true};
        /** Newest load request; bumped under Mutex (PublishPending, Stop), read anywhere. */
        std::atomic<std::uint64_t> LoadGeneration{0};
        /** Generation the worker last started loading (worker thread only). */
        std::uint64_t CurrentGeneration = 0;
        /** A requested item is shown as Loading until its load finishes (guarded by Mutex). */
        bool bPendingLoad = false;
        /** v16: the current item is cued (shown paused, nothing loaded) at this position (guarded by Mutex). */
        std::optional<std::chrono::milliseconds> CuedPosition;
        /** v16, worker thread: loads the cued item from its position. @return False if nothing is cued. */
        bool ResumeCue();
        /** Serialises snapshot delivery: the pending publish runs on the caller's thread, the rest on the worker. */
        std::recursive_mutex PublishOrder;

        // --- Prefetch (guarded by Mutex) ---
        std::vector<std::string> PrefetchPlan;
        std::set<std::string> PrefetchFailed;
        std::string PrefetchCurrent;
        std::optional<std::stop_source> PrefetchCancel;
        std::uint64_t PlannedRevision = ~0ull;
        std::condition_variable_any PrefetchCv;

        std::jthread Worker;
        std::jthread Prefetcher;
        std::jthread Preloader;
    };
} // namespace unsignedhx
