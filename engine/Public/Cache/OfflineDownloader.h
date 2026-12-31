#pragma once
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <set>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Stream/StreamSource.h"

namespace unsignedhx {
    class AudioCacheManager;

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

    /**
     * @brief Offline downloads ("Download" on a playlist or album, plan 7.7.1): fetches whole
     *        tracks into the encrypted audio cache and pins them so eviction never drops them.
     *
     * One worker thread, one track at a time, so a 500-track playlist never becomes a burst
     * (CONTRIBUTING.md rule 6: the stream resolver's InnerTube calls go through the RateLimiter,
     * and the media fetches are sequential). A track that's already cached is only pinned.
     * Unpinning keeps the file as ordinary cache, which LRU eviction may later drop.
     *
     * @note Thread-safe: Enqueue/Unpin/IsDownloaded may be called from any thread. The progress
     *       callback runs on the worker thread.
     * @see docs/engine/CACHE_AND_ENCRYPTION.md, docs/ui/QT_UI.md (playlist page)
     */
    class OfflineDownloader {
    public:
        /** Downloads a whole track (normally DownloadStream; tests inject a fake). */
        using DownloadFn = std::function<Result<DownloadedTrack>(const std::string& VideoId, const std::stop_token& Token)>;
        /** Called after every track and once when the queue drains. */
        using ProgressFn = std::function<void(const DownloadProgress& Progress)>;

        /**
         * @param InCache The audio cache that stores and pins the tracks (outlives this object).
         * @param InDownload Fetches one track.
         * @param InOnProgress Progress sink (may be empty).
         */
        OfflineDownloader(AudioCacheManager& InCache, DownloadFn InDownload, ProgressFn InOnProgress);
        /** @brief Cancels the running download and joins the worker. */
        ~OfflineDownloader();
        OfflineDownloader(const OfflineDownloader&) = delete;
        OfflineDownloader& operator=(const OfflineDownloader&) = delete;

        /** @brief Queues tracks for download + pin (ids already queued or pinned are skipped). */
        void Enqueue(const std::vector<std::string>& VideoIds);
        /** @brief Releases pins (and drops queued ones). The files stay as normal cache. */
        Result<void> Unpin(const std::vector<std::string>& VideoIds);
        /** @brief True if the track is pinned in the cache (an offline download). */
        bool IsDownloaded(const std::string& VideoId) const;
        /** @brief True if the track is queued or downloading right now. */
        bool IsPending(const std::string& VideoId) const;
        /**
         * @brief v22 network policy (ADR-0343): true = don't start downloads. A download in flight
         *        is cancelled and goes back to the front of the queue (not counted as failed); the
         *        queue resumes on SetHeld(false). The worker sends a progress event with
         *        bWaitingForNetwork whenever the hold changes while tracks are queued.
         */
        void SetHeld(bool bHold);
        /** @brief The last SetHeld. */
        bool IsHeld() const;
        /** @brief Blocks until the queue is empty (tests only; never returns while held with tracks queued). */
        void WaitIdle();

    private:
        /** Worker loop: pops one id at a time and downloads it. */
        void Run(std::stop_token Token);

        /** Cache that stores and pins (not owned). */
        AudioCacheManager& Cache;
        /** Track fetcher. */
        DownloadFn Download;
        /** Progress sink. */
        ProgressFn OnProgress;

        /** Guards every member below. */
        mutable std::mutex Mutex;
        /** Wakes the worker (new work) and WaitIdle (queue drained). */
        std::condition_variable_any Wake;
        /** Ids waiting, in order. */
        std::deque<std::string> Queue;
        /** Queued + running ids, for de-duplication and IsPending. */
        std::set<std::string> Pending;
        /** The id being downloaded now (empty when idle). */
        std::string Current;
        /** Counters of the current batch. */
        DownloadProgress Batch;
        /** SetHeld(true): the worker doesn't start downloads. */
        bool bHeld = false;
        /** The hold changed with tracks queued: the worker sends a bWaitingForNetwork event. */
        bool bHoldNotice = false;
        /** Cancels the running download (SetHeld). */
        std::stop_source JobCancel;
        /** The running download was cancelled by SetHeld: re-queue it instead of failing it. */
        bool bJobHeld = false;

        /** Last: joined first in destruction, before the state above goes away. */
        std::jthread Worker;
    };
} // namespace unsignedhx
