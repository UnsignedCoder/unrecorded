#include "engine/Public/Cache/OfflineDownloader.h"

#include <algorithm>

#include "engine/Public/Cache/AudioCacheManager.h"
#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

OfflineDownloader::OfflineDownloader(AudioCacheManager& InCache, DownloadFn InDownload, ProgressFn InOnProgress)
    : Cache(InCache), Download(std::move(InDownload)), OnProgress(std::move(InOnProgress)) {
    Worker = std::jthread([this](std::stop_token Token) { Run(Token); });
}

OfflineDownloader::~OfflineDownloader() {
    Worker.request_stop();
    Wake.notify_all();
    if (Worker.joinable()) {
        Worker.join();
    }
}

void OfflineDownloader::Enqueue(const std::vector<std::string>& VideoIds) {
    int Added = 0;
    {
        std::scoped_lock Lock(Mutex);
        for (const std::string& Id : VideoIds) {
            if (Id.empty() || Pending.contains(Id) || Cache.IsPinned(Id)) {
                continue;
            }
            Pending.insert(Id);
            Queue.push_back(Id);
            ++Added;
        }
        Batch.Total += Added;
    }
    if (Added > 0) {
        YTM_LOG(LogCache, Info, "Offline download: {} track(s) queued", Added);
        Wake.notify_all();
    }
}

Result<void> OfflineDownloader::Unpin(const std::vector<std::string>& VideoIds) {
    Result<void> Outcome;
    std::scoped_lock Lock(Mutex);
    for (const std::string& Id : VideoIds) {
        if (Id != Current && Pending.erase(Id) > 0) {
            Queue.erase(std::remove(Queue.begin(), Queue.end(), Id), Queue.end());
            Batch.Total = std::max(Batch.Done, Batch.Total - 1);
            continue;
        }
        if (Cache.IsPinned(Id)) {
            if (Result<void> R = Cache.SetPinned(Id, false); !R) {
                Outcome = R;
            }
        }
    }
    return Outcome;
}

bool OfflineDownloader::IsDownloaded(const std::string& VideoId) const {
    return Cache.IsPinned(VideoId);
}

bool OfflineDownloader::IsPending(const std::string& VideoId) const {
    std::scoped_lock Lock(Mutex);
    return Pending.contains(VideoId);
}

void OfflineDownloader::WaitIdle() {
    std::unique_lock Lock(Mutex);
    Wake.wait(Lock, [this] { return Pending.empty(); });
}

void OfflineDownloader::Run(std::stop_token Token) {
    while (!Token.stop_requested()) {
        std::string VideoId;
        {
            std::unique_lock Lock(Mutex);
            if (!Wake.wait(Lock, Token, [this] { return !Queue.empty(); })) {
                return; // stop requested
            }
            VideoId = Queue.front();
            Queue.pop_front();
            Current = VideoId;
        }

        std::string Error;
        if (Cache.IsCached(VideoId)) {
            if (Result<void> Pinned = Cache.SetPinned(VideoId, true); !Pinned) {
                Error = Pinned.error().Message;
            }
        } else if (Result<DownloadedTrack> Track = Download(VideoId, Token); !Track) {
            Error = Track.error().Message;
        } else if (Result<void> Stored = Cache.Store(VideoId, Track->Bytes, Track->Itag, Track->LoudnessDb); !Stored) {
            Error = Stored.error().Message;
        } else if (Result<void> Pinned = Cache.SetPinned(VideoId, true); !Pinned) {
            Error = Pinned.error().Message;
        }
        if (!Error.empty()) {
            YTM_LOG(LogCache, Warning, "Offline download of a track failed: {}", Error);
        }

        DownloadProgress Step;
        DownloadProgress Final;
        bool bDrained = false;
        {
            std::scoped_lock Lock(Mutex);
            Pending.erase(VideoId);
            Current.clear();
            ++Batch.Done;
            if (!Error.empty()) {
                ++Batch.Failed;
                Batch.Error = Error;
            }
            Step = Batch;
            Step.VideoId = VideoId;
            if (Queue.empty()) {
                bDrained = true;
                Final = Batch;
                Final.bFinished = true;
                Batch = {};
            }
        }
        if (OnProgress) {
            OnProgress(Step);
            if (bDrained) {
                OnProgress(Final);
            }
        }
        if (bDrained) {
            YTM_LOG(LogCache, Info, "Offline download batch done: {} of {} ok", Final.Done - Final.Failed, Final.Total);
            Wake.notify_all(); // WaitIdle
        }
    }
}

} // namespace unsignedhx
