#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "engine/Public/Cache/AudioCacheManager.h"
#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /** @brief Where an offline download batch stands (published as Events::DownloadProgress). */
    struct DownloadProgress {
        /** Track just finished (or failed); empty on the final event of an idle queue. */
        std::string VideoId;
        /** Tracks finished in this batch, failures included. */
        int Done = 0;
        /** Tracks in this batch (finished + queued + running). */
        int Total = 0;
        /** Tracks of this batch that failed. */
        int Failed = 0;
        /** True when the queue ran dry: the batch counters reset after this event. */
        bool bFinished = false;
        /** Last failure message of the batch, if any. */
        std::string Error;
        /**
         * v22: the network policy holds the queue (mobile data with "Download using mobile data"
         * off, or offline); the remaining tracks wait for Wi-Fi. Sent when the hold starts or ends
         * while tracks are queued; VideoId is empty then.
         */
        bool bWaitingForNetwork = false;
    };

    /** @brief State of one track as an offline download (v24). */
    enum class DownloadState : std::uint8_t {
        /** Not a download. */
        None,
        /** Waiting for its turn, for Wi-Fi or for the platform to let downloads run. */
        Queued,
        /** Being fetched now. */
        Downloading,
        /** On disk and pinned. */
        Downloaded,
        /** Gave up; asking for it again continues from the bytes on disk. */
        Failed,
    };

    /** @brief One track of the download queue (v24). */
    struct DownloadItem {
        /** What is downloaded. */
        DownloadTrack Track;
        DownloadState State = DownloadState::None;
        /** Bytes on disk so far (Downloading only). */
        std::uint64_t DoneBytes = 0;
        /** Size of the whole file (0 until known). */
        std::uint64_t TotalBytes = 0;
        /** Why it failed. */
        std::string Error{};
    };

    /** @brief The queue in one look, for a notification or a header (v24). Cheap: no list copy. */
    struct DownloadSummary {
        /** Counters of the running batch (VideoId, bFinished and Error stay empty). */
        DownloadProgress Batch;
        /** The track being fetched, if any. */
        std::optional<DownloadItem> Current;
        /** Tracks waiting or running. */
        int Pending = 0;
        /** Tracks that failed and wait for a retry. */
        int Failed = 0;
        /** The platform hasn't let downloads run (SetSuspended). */
        bool bSuspended = false;
    };

    /** @brief A track's file, opened for reading at any offset (what the downloader copies). */
    struct DownloadSource {
        /** Identity of the file: a resume continues only into the same one. */
        DownloadSourceId Id;
        /** YouTube's loudness of the track, kept with the copy for normalisation. */
        std::optional<double> LoudnessDb;
        /** Reads at Offset; returns the bytes read (0 = end). Blocking, called from the worker. */
        std::function<Result<std::size_t>(std::uint64_t Offset, std::span<std::byte> Out)> Read;
    };

    /**
     * @brief Offline downloads ("Download" on a playlist or album, plan 7.7.1): fetches whole
     *        tracks into the encrypted audio cache and pins them so eviction never drops them.
     *
     * One worker thread, one track at a time, so a 500-track playlist never becomes a burst
     * (CONTRIBUTING.md rule 6: the stream resolver's InnerTube calls go through the RateLimiter,
     * and the media fetches are sequential). A track that's already cached is only pinned.
     * Unpinning keeps the file as ordinary cache, which LRU eviction may later drop.
     *
     * v24 (ADR-0354):
     * - **Resume.** Bytes go to an encrypted partial file as they arrive. A download that was cut
     *   off (network, hold, shutdown, killed process) reopens the source, checks that it is the
     *   same file (format, size, version) and that the last stored record still matches the
     *   server's bytes, and continues there. Otherwise it starts over.
     * - **Retry.** A network error is tried again after Options::RetryDelays; any progress resets
     *   the count. Then the track is Failed and keeps its partial file.
     * - **The queue survives a restart**: Persist() saves it in the sealed inventory, the
     *   constructor loads it.
     *
     * @note Thread-safe: every public call may come from any thread. The callbacks run without a
     *       lock held, on the worker thread or on the thread that made the change.
     * @see docs/engine/CACHE_AND_ENCRYPTION.md, docs/ui/QT_UI.md (playlist page)
     */
    class OfflineDownloader {
    public:
        /** Opens one track (normally OpenDownloadSource; tests inject a fake). */
        using OpenFn = std::function<Result<DownloadSource>(const std::string& VideoId, const std::stop_token& Token)>;

        /** @brief Who wants to know. Every member may be empty. */
        struct Callbacks {
            /** Called after every track and once when the queue drains. */
            std::function<void(const DownloadProgress& Progress)> OnProgress;
            /**
             * One track changed (state, or bytes at most every Options::ProgressInterval); nullopt
             * when many did at once (queued, cancelled): re-read what you show.
             */
            std::function<void(const std::optional<DownloadItem>& Item)> OnItem;
        };

        /** @brief Timing and start state. Defaults are the app's; tests shrink the delays. */
        struct Options {
            /** Waits before trying a track again after a network error. */
            std::vector<std::chrono::milliseconds> RetryDelays{std::chrono::seconds{2}, std::chrono::seconds{5}, std::chrono::seconds{15},
                                                               std::chrono::seconds{30}, std::chrono::seconds{60}};
            /** Least time between two byte-progress callbacks. */
            std::chrono::milliseconds ProgressInterval{250};
            /** Start held by the network policy, until the first SetHeld(false). */
            bool bHeld = false;
            /** Start suspended by the platform (SetSuspended). */
            bool bSuspended = false;
        };

        // Two constructors, not a default argument: see LibrarySyncScheduler.
        /**
         * @param InCache The audio cache that stores and pins the tracks (outlives this object).
         * @param InOpen Opens one track's source.
         * @param InCallbacks Progress sinks.
         */
        OfflineDownloader(AudioCacheManager& InCache, OpenFn InOpen, Callbacks InCallbacks);
        OfflineDownloader(AudioCacheManager& InCache, OpenFn InOpen, Callbacks InCallbacks, Options InOptions);
        /** @brief Stop(). */
        ~OfflineDownloader();
        OfflineDownloader(const OfflineDownloader&) = delete;
        OfflineDownloader& operator=(const OfflineDownloader&) = delete;

        /** @brief Stops the running download (it resumes next time) and joins the worker. No callback runs afterwards from it. */
        void Stop();
        /** @brief Queues tracks for download + pin (ids already queued or pinned are skipped; failed ones are tried again). */
        void Enqueue(const std::vector<DownloadTrack>& Tracks);
        /** @brief Queues every failed track again. */
        void RetryFailed();
        /** @brief Releases pins, and drops queued, running and failed ones. The files of pinned tracks stay as normal cache. */
        Result<void> Unpin(const std::vector<std::string>& VideoIds);
        /** @brief Drops everything queued or running (failed ones stay listed). Finished downloads are kept. */
        void CancelAll();
        /** @brief Cancels everything and deletes every download from disk. */
        Result<void> RemoveAll();
        /** @brief Saves the unfinished downloads (writes the sealed inventory: not on a UI thread). */
        void Persist();

        /** @brief True if the track is pinned in the cache (an offline download). */
        bool IsDownloaded(const std::string& VideoId) const;
        /** @brief True if the track is queued or downloading right now. */
        bool IsPending(const std::string& VideoId) const;
        /** @brief State of one track. */
        DownloadItem GetItem(const std::string& VideoId) const;
        /** @brief The running track, the queue in order, then the failed ones. */
        std::vector<DownloadItem> GetItems() const;
        /** @brief Counters and the running track. */
        DownloadSummary GetSummary() const;

        /**
         * @brief v22 network policy (ADR-0343): true = don't start downloads. A download in flight
         *        is cancelled and goes back to the front of the queue (not counted as failed); the
         *        queue resumes on SetHeld(false). The worker sends a progress event with
         *        bWaitingForNetwork whenever the hold changes while tracks are queued.
         */
        void SetHeld(bool bHold);
        /** @brief The last SetHeld. */
        bool IsHeld() const;
        /**
         * @brief v24: the platform decides when downloads may run (Android: only while a transfer
         *        job or a foreground service runs, ADR-0355). Works like SetHeld, without the
         *        "waiting for Wi-Fi" event.
         */
        void SetSuspended(bool bSuspend);
        /** @brief Blocks until the queue is empty (tests only; never returns while held with tracks queued). */
        void WaitIdle();

    private:
        /** Why the running download was told to stop. */
        enum class Interruption : std::uint8_t {
            None,
            /** Held or suspended: back to the front of the queue. */
            Hold,
            /** The user cancelled it: forget it, and its partial file. */
            Drop,
        };
        /** How one attempt ended. */
        struct Attempt {
            Result<void> Outcome;
            /** The network failed: worth another try. */
            bool bRetry = false;
        };

        /** Worker loop: pops one id at a time and downloads it. */
        void Run(std::stop_token Token);
        /** One track with retries. */
        Result<void> Fetch(const DownloadTrack& Track, const std::stop_token& Token);
        /** One attempt: open, resume, copy, store, pin. bOutProgress: it stored new bytes. */
        Attempt FetchOnce(const DownloadTrack& Track, const std::stop_token& Token, bool& bOutProgress);
        /** Records the byte counts of the running track and calls OnItem when it is due. */
        void NoteBytes(std::uint64_t Done, std::uint64_t Total, bool bForce);
        /** Stops the running download for Why. Caller holds Mutex. */
        void InterruptLocked(Interruption Why);
        /** Drops a queued, running or failed track. Caller holds Mutex. @return false if it was none of these. */
        bool DropLocked(const std::string& VideoId);
        /** GetItem without the cache lookup. Caller holds Mutex. */
        std::optional<DownloadItem> FindLocked(const std::string& VideoId) const;
        void Notify(const std::optional<DownloadItem>& Item) const;

        /** Cache that stores and pins (not owned). */
        AudioCacheManager& Cache;
        /** Source opener. */
        OpenFn Open;
        /** Progress sinks. */
        Callbacks Sinks;
        /** Timing. */
        Options Opts;

        /** Serialises Persist (snapshot + write), so an older queue never overwrites a newer one. Taken before Mutex. */
        std::mutex PersistMutex;
        /** Guards every member below. */
        mutable std::mutex Mutex;
        /** Wakes the worker (new work) and WaitIdle (queue drained). */
        std::condition_variable_any Wake;
        /** Tracks waiting, in order. */
        std::deque<DownloadTrack> Queue;
        /** Queued + running ids, for de-duplication and IsPending. */
        std::set<std::string> Pending;
        /** Tracks that gave up. */
        std::vector<QueuedDownload> Failed;
        /** The track being downloaded now. */
        std::optional<DownloadItem> Current;
        /** When OnItem last reported bytes. */
        std::chrono::steady_clock::time_point LastBytesNotice;
        /** Counters of the current batch. */
        DownloadProgress Batch;
        /** SetHeld(true): the worker doesn't start downloads. */
        bool bHeld = false;
        /** SetSuspended(true): same, decided by the platform. */
        bool bSuspended = false;
        /** The hold changed with tracks queued: the worker sends a bWaitingForNetwork event. */
        bool bHoldNotice = false;
        /** Cancels the running download. */
        std::stop_source JobCancel;
        /** Why it was cancelled. */
        Interruption JobEnd = Interruption::None;

        /** Last: joined first in destruction, before the state above goes away. */
        std::jthread Worker;
    };
} // namespace unsignedhx
