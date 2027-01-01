#include "engine/Public/Cache/OfflineDownloader.h"

#include <algorithm>
#include <cstring>
#include <utility>

#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

namespace {
    /** Errors a new attempt may fix: the network, or a server having a bad moment. */
    bool IsTransient(const Error& E) {
        switch (E.Code) {
            case ErrorCode::NetworkUnavailable:
            case ErrorCode::Timeout:
            case ErrorCode::RateLimited:
            case ErrorCode::IoError: // a short answer from the media server
                return true;
            case ErrorCode::HttpError:
                return E.HttpStatus == 429 || E.HttpStatus >= 500;
            default:
                return false;
        }
    }
} // namespace

OfflineDownloader::OfflineDownloader(AudioCacheManager& InCache, OpenFn InOpen, Callbacks InCallbacks)
    : OfflineDownloader(InCache, std::move(InOpen), std::move(InCallbacks), Options{}) {}

OfflineDownloader::OfflineDownloader(AudioCacheManager& InCache, OpenFn InOpen, Callbacks InCallbacks, Options InOptions)
    : Cache(InCache), Open(std::move(InOpen)), Sinks(std::move(InCallbacks)), Opts(std::move(InOptions)), bHeld(Opts.bHeld), bSuspended(Opts.bSuspended) {
    // What the last run didn't finish.
    for (QueuedDownload& Item : Cache.GetDownloadQueue()) {
        if (Cache.IsPinned(Item.Track.VideoId)) {
            continue;
        }
        if (Item.bFailed) {
            Failed.push_back(std::move(Item));
        } else if (Pending.insert(Item.Track.VideoId).second) {
            Queue.push_back(std::move(Item.Track));
        }
    }
    Batch.Total = static_cast<int>(Queue.size());
    if (!Queue.empty()) {
        YTM_LOG(LogCache, Info, "Offline download: {} unfinished track(s) from the last run", Queue.size());
    }
    Worker = std::jthread([this](std::stop_token Token) { Run(Token); });
}

OfflineDownloader::~OfflineDownloader() {
    Stop();
}

void OfflineDownloader::Stop() {
    Worker.request_stop();
    Wake.notify_all();
    if (Worker.joinable()) {
        Worker.join();
    }
}

void OfflineDownloader::Notify(const std::optional<DownloadItem>& Item) const {
    if (Sinks.OnItem) {
        Sinks.OnItem(Item);
    }
}

// --- Commands ---

void OfflineDownloader::Enqueue(const std::vector<DownloadTrack>& Tracks) {
    int Added = 0;
    std::optional<DownloadItem> One;
    {
        std::scoped_lock Lock(Mutex);
        for (const DownloadTrack& Track : Tracks) {
            if (Track.VideoId.empty() || Pending.contains(Track.VideoId) || Cache.IsPinned(Track.VideoId)) {
                continue;
            }
            DownloadTrack Wanted = Track;
            if (const auto Before = std::ranges::find_if(Failed, [&Track](const QueuedDownload& Item) { return Item.Track.VideoId == Track.VideoId; });
                Before != Failed.end()) {
                if (Wanted.Artists.empty() && Wanted.Thumbnail.empty()) {
                    Wanted = Before->Track; // a retry by id keeps what the list showed
                }
                Failed.erase(Before);
            }
            Pending.insert(Track.VideoId);
            One = DownloadItem{.Track = Wanted, .State = DownloadState::Queued};
            Queue.push_back(std::move(Wanted));
            ++Added;
        }
        Batch.Total += Added;
    }
    if (Added > 0) {
        YTM_LOG(LogCache, Info, "Offline download: {} track(s) queued", Added);
        Wake.notify_all();
        Notify(Added == 1 ? One : std::nullopt);
    }
}

void OfflineDownloader::RetryFailed() {
    std::vector<DownloadTrack> Again;
    {
        std::scoped_lock Lock(Mutex);
        for (const QueuedDownload& Item : Failed) {
            Again.push_back(Item.Track);
        }
    }
    Enqueue(Again);
}

void OfflineDownloader::InterruptLocked(const Interruption Why) {
    if (!Current || JobEnd == Interruption::Drop) {
        return; // a dropped track never comes back to the queue
    }
    JobEnd = Why;
    JobCancel.request_stop();
}

bool OfflineDownloader::DropLocked(const std::string& VideoId) {
    if (Current && Current->Track.VideoId == VideoId) {
        InterruptLocked(Interruption::Drop); // the worker takes it out of the counters
        return true;
    }
    if (Pending.erase(VideoId) > 0) {
        std::erase_if(Queue, [&VideoId](const DownloadTrack& Track) { return Track.VideoId == VideoId; });
        Batch.Total = std::max(Batch.Done, Batch.Total - 1);
        return true;
    }
    return std::erase_if(Failed, [&VideoId](const QueuedDownload& Item) { return Item.Track.VideoId == VideoId; }) > 0;
}

Result<void> OfflineDownloader::Unpin(const std::vector<std::string>& VideoIds) {
    Result<void> Outcome;
    {
        std::scoped_lock Lock(Mutex);
        for (const std::string& Id : VideoIds) {
            (void)DropLocked(Id);
            if (Cache.IsPinned(Id)) {
                if (Result<void> R = Cache.SetPinned(Id, false); !R) {
                    Outcome = R;
                }
            }
        }
    }
    Wake.notify_all(); // the queue may have drained
    Persist();
    Notify(std::nullopt);
    return Outcome;
}

void OfflineDownloader::CancelAll() {
    {
        std::scoped_lock Lock(Mutex);
        for (const DownloadTrack& Track : Queue) {
            Pending.erase(Track.VideoId);
        }
        Batch.Total = std::max(Batch.Done, Batch.Total - static_cast<int>(Queue.size()));
        Queue.clear();
        InterruptLocked(Interruption::Drop);
        if (!Current) {
            Batch = {};
        }
    }
    YTM_LOG(LogCache, Info, "Offline downloads cancelled");
    Wake.notify_all();
    Persist();
    Notify(std::nullopt);
}

Result<void> OfflineDownloader::RemoveAll() {
    {
        std::scoped_lock Lock(Mutex);
        Failed.clear();
    }
    CancelAll();
    Result<void> Removed = Cache.RemoveDownloads();
    Notify(std::nullopt);
    return Removed;
}

void OfflineDownloader::Persist() {
    std::scoped_lock Serial(PersistMutex);
    std::vector<QueuedDownload> Rows;
    {
        std::scoped_lock Lock(Mutex);
        Rows.reserve(Queue.size() + Failed.size() + 1);
        if (Current && JobEnd != Interruption::Drop) {
            Rows.push_back({.Track = Current->Track});
        }
        for (const DownloadTrack& Track : Queue) {
            Rows.push_back({.Track = Track});
        }
        Rows.insert(Rows.end(), Failed.begin(), Failed.end());
    }
    if (const Result<void> Saved = Cache.SetDownloadQueue(std::move(Rows)); !Saved) {
        YTM_LOG(LogCache, Warning, "The download queue wasn't saved: {}", Saved.error().ToString());
    }
}

// --- Queries ---

bool OfflineDownloader::IsDownloaded(const std::string& VideoId) const {
    return Cache.IsPinned(VideoId);
}

bool OfflineDownloader::IsPending(const std::string& VideoId) const {
    std::scoped_lock Lock(Mutex);
    return Pending.contains(VideoId);
}

std::optional<DownloadItem> OfflineDownloader::FindLocked(const std::string& VideoId) const {
    if (Current && Current->Track.VideoId == VideoId) {
        return JobEnd == Interruption::Drop ? std::nullopt : Current;
    }
    if (Pending.contains(VideoId)) {
        const auto It = std::ranges::find(Queue, VideoId, &DownloadTrack::VideoId);
        return DownloadItem{.Track = It != Queue.end() ? *It : DownloadTrack{.VideoId = VideoId}, .State = DownloadState::Queued};
    }
    for (const QueuedDownload& Item : Failed) {
        if (Item.Track.VideoId == VideoId) {
            return DownloadItem{.Track = Item.Track, .State = DownloadState::Failed, .Error = Item.Error};
        }
    }
    return std::nullopt;
}

DownloadItem OfflineDownloader::GetItem(const std::string& VideoId) const {
    {
        std::scoped_lock Lock(Mutex);
        if (std::optional<DownloadItem> Found = FindLocked(VideoId)) {
            return std::move(*Found);
        }
    }
    return DownloadItem{.Track = {.VideoId = VideoId}, .State = Cache.IsPinned(VideoId) ? DownloadState::Downloaded : DownloadState::None};
}

std::vector<DownloadItem> OfflineDownloader::GetItems() const {
    std::scoped_lock Lock(Mutex);
    std::vector<DownloadItem> Out;
    Out.reserve(Queue.size() + Failed.size() + 1);
    if (Current && JobEnd != Interruption::Drop) {
        Out.push_back(*Current);
    }
    for (const DownloadTrack& Track : Queue) {
        Out.push_back({.Track = Track, .State = DownloadState::Queued});
    }
    for (const QueuedDownload& Item : Failed) {
        Out.push_back({.Track = Item.Track, .State = DownloadState::Failed, .Error = Item.Error});
    }
    return Out;
}

DownloadSummary OfflineDownloader::GetSummary() const {
    std::scoped_lock Lock(Mutex);
    DownloadSummary Out;
    Out.Batch = Batch;
    Out.Batch.bWaitingForNetwork = bHeld && !Pending.empty();
    if (Current && JobEnd != Interruption::Drop) {
        Out.Current = Current;
    }
    Out.Pending = static_cast<int>(Queue.size()) + (Out.Current ? 1 : 0);
    Out.Failed = static_cast<int>(Failed.size());
    Out.bSuspended = bSuspended;
    return Out;
}

// --- Holds ---

void OfflineDownloader::SetHeld(const bool bHold) {
    {
        std::scoped_lock Lock(Mutex);
        if (bHeld == bHold) {
            return;
        }
        bHeld = bHold;
        bHoldNotice = !Pending.empty();
        if (bHold) {
            InterruptLocked(Interruption::Hold);
        }
    }
    YTM_LOG(LogCache, Info, "Offline downloads {}", bHold ? "wait for an allowed network" : "may run");
    Wake.notify_all();
}

bool OfflineDownloader::IsHeld() const {
    std::scoped_lock Lock(Mutex);
    return bHeld;
}

void OfflineDownloader::SetSuspended(const bool bSuspend) {
    {
        std::scoped_lock Lock(Mutex);
        if (bSuspended == bSuspend) {
            return;
        }
        bSuspended = bSuspend;
        if (bSuspend) {
            InterruptLocked(Interruption::Hold);
        }
    }
    YTM_LOG(LogCache, Info, "Offline downloads {}", bSuspend ? "suspended by the platform" : "allowed by the platform");
    Wake.notify_all();
}

void OfflineDownloader::WaitIdle() {
    std::unique_lock Lock(Mutex);
    Wake.wait(Lock, [this] { return Pending.empty(); });
}

// --- Worker ---

void OfflineDownloader::NoteBytes(const std::uint64_t Done, const std::uint64_t Total, const bool bForce) {
    std::optional<DownloadItem> Item;
    {
        std::scoped_lock Lock(Mutex);
        if (!Current) {
            return;
        }
        Current->DoneBytes = Done;
        Current->TotalBytes = Total;
        const auto Now = std::chrono::steady_clock::now();
        if (JobEnd == Interruption::None && (bForce || Now - LastBytesNotice >= Opts.ProgressInterval)) {
            LastBytesNotice = Now;
            Item = Current;
        }
    }
    if (Item) {
        Notify(Item);
    }
}

OfflineDownloader::Attempt OfflineDownloader::FetchOnce(const DownloadTrack& Track, const std::stop_token& Token, bool& bOutProgress) {
    const auto Failure = [](const Error& E) { return Attempt{std::unexpected(E), IsTransient(E)}; };
    Result<DownloadSource> Source = Open(Track.VideoId, Token);
    if (!Source) {
        return Failure(Source.error());
    }
    const std::uint64_t Total = Source->Id.TotalBytes;
    std::vector<std::uint8_t> Bytes;
    Result<std::unique_ptr<PartialDownload>> Partial = Cache.OpenPartial(Track.VideoId, Source->Id, Bytes);
    if (!Partial) {
        return {std::unexpected(Partial.error()), false};
    }
    // A rejected media URL (403, 410) is worth reopening: the next attempt gets a fresh one.
    const auto ReadFailure = [](const Error& E) { return Attempt{std::unexpected(E), IsTransient(E) || E.Code == ErrorCode::HttpError}; };
    // Fills Out from Offset, stopping between reads when the download is cancelled.
    const auto ReadFully = [&](const std::uint64_t Offset, const std::span<std::uint8_t> Out) -> Result<void> {
        std::size_t Filled = 0;
        while (Filled < Out.size()) {
            if (Token.stop_requested()) {
                return MakeError(ErrorCode::Cancelled, "download cancelled");
            }
            const Result<std::size_t> Got = Source->Read(Offset + Filled, std::as_writable_bytes(Out.subspan(Filled)));
            if (!Got) {
                return std::unexpected(Got.error());
            }
            if (*Got == 0) {
                return MakeError(ErrorCode::IoError, "stream ended early");
            }
            Filled += *Got;
        }
        return {};
    };

    if (const std::uint64_t Stored = (*Partial)->GetBytes(); Stored > 0) {
        // Same format, size and version as last time. The bytes themselves must match too: one
        // stored record is fetched again and compared before anything is added behind it.
        const std::uint64_t LastRecord = (Stored - 1) / PartialDownload::RecordBytes * PartialDownload::RecordBytes;
        std::vector<std::uint8_t> Check(static_cast<std::size_t>(Stored - LastRecord));
        if (const Result<void> Read = ReadFully(LastRecord, Check); !Read) {
            return ReadFailure(Read.error());
        }
        if (std::memcmp(Check.data(), Bytes.data() + LastRecord, Check.size()) != 0) {
            YTM_LOG(LogCache, Info, "Offline download: the source changed, starting over");
            if (const Result<void> Fresh = (*Partial)->Restart(); !Fresh) {
                return {Fresh, false};
            }
        } else {
            YTM_LOG(LogCache, Info, "Offline download: resuming at {} of {} bytes", Stored, Total);
        }
    }
    NoteBytes((*Partial)->GetBytes(), Total, true);
    while ((*Partial)->GetBytes() < Total) {
        const std::uint64_t At = (*Partial)->GetBytes();
        const std::span<std::uint8_t> Record =
            std::span(Bytes).subspan(static_cast<std::size_t>(At), static_cast<std::size_t>(std::min<std::uint64_t>(PartialDownload::RecordBytes, Total - At)));
        if (const Result<void> Read = ReadFully(At, Record); !Read) {
            return ReadFailure(Read.error());
        }
        if (const Result<void> Written = (*Partial)->Append(Record); !Written) {
            return {Written, false};
        }
        bOutProgress = true;
        NoteBytes((*Partial)->GetBytes(), Total, false);
    }
    Partial->reset(); // closed before PinDownload deletes it
    if (Token.stop_requested()) {
        return {MakeError(ErrorCode::Cancelled, "download cancelled"), false};
    }
    if (Result<void> Stored = Cache.Store(Track.VideoId, Bytes, Source->Id.Itag, Source->LoudnessDb); !Stored) {
        return {Stored, false};
    }
    return {Cache.PinDownload(Track), false};
}

Result<void> OfflineDownloader::Fetch(const DownloadTrack& Track, const std::stop_token& Token) {
    if (Cache.IsCached(Track.VideoId)) {
        return Cache.PinDownload(Track);
    }
    std::size_t Tries = 0;
    while (true) {
        bool bProgress = false;
        Attempt Last = FetchOnce(Track, Token, bProgress);
        if (Last.Outcome || !Last.bRetry || Token.stop_requested()) {
            return std::move(Last.Outcome);
        }
        if (bProgress) {
            Tries = 0;
        }
        if (Tries >= Opts.RetryDelays.size()) {
            return std::move(Last.Outcome);
        }
        YTM_LOG(LogCache, Info, "Offline download interrupted ({}); trying again in {} ms", Last.Outcome.error().ToString(), Opts.RetryDelays[Tries].count());
        std::unique_lock Lock(Mutex);
        (void)Wake.wait_for(Lock, Token, Opts.RetryDelays[Tries], [] { return false; }); // a hold or cancel ends the wait
        ++Tries;
    }
}

void OfflineDownloader::Run(std::stop_token Token) {
    while (!Token.stop_requested()) {
        DownloadTrack Track;
        std::stop_token JobToken;
        DownloadItem Started;
        {
            std::unique_lock Lock(Mutex);
            if (!Wake.wait(Lock, Token, [this] { return (!Queue.empty() && !bHeld && !bSuspended) || bHoldNotice; })) {
                return; // stop requested
            }
            if (bHoldNotice) {
                bHoldNotice = false;
                DownloadProgress Notice = Batch;
                Notice.VideoId.clear();
                Notice.bWaitingForNetwork = bHeld;
                Lock.unlock();
                if (Sinks.OnProgress) {
                    Sinks.OnProgress(Notice);
                }
                continue;
            }
            Track = std::move(Queue.front());
            Queue.pop_front();
            Current = DownloadItem{.Track = Track, .State = DownloadState::Downloading};
            Started = *Current;
            JobCancel = std::stop_source{};
            JobToken = JobCancel.get_token();
            JobEnd = Interruption::None;
        }
        Notify(Started);
        std::string Error;
        {
            // Shutdown cancels the job too.
            const std::stop_callback OnShutdown(Token, [this] { JobCancel.request_stop(); });
            if (const Result<void> Done = Fetch(Track, JobToken); !Done) {
                Error = Done.error().Message.empty() ? Done.error().ToString() : Done.error().Message;
            }
        }
        if (!Error.empty() && Token.stop_requested()) {
            return; // shutting down: the saved queue still has it, and its bytes are on disk
        }

        DownloadProgress Step;
        DownloadProgress Final;
        DownloadItem Ended{.Track = Track, .State = DownloadState::Downloaded};
        bool bDrained = false;
        bool bDropped = false;
        {
            std::scoped_lock Lock(Mutex);
            const Interruption Why = std::exchange(JobEnd, Interruption::None);
            Current.reset();
            if (Why == Interruption::Hold && !Error.empty()) {
                // Cancelled by the network policy or the platform: it waits at the front of the queue.
                Ended.State = DownloadState::Queued;
                Queue.push_front(Track);
            } else {
                Pending.erase(Track.VideoId);
                bDropped = Why == Interruption::Drop;
                if (bDropped) {
                    Ended.State = DownloadState::None;
                    Batch.Total = std::max(Batch.Done, Batch.Total - 1);
                } else {
                    ++Batch.Done;
                    if (!Error.empty()) {
                        ++Batch.Failed;
                        Batch.Error = Error;
                        Ended.State = DownloadState::Failed;
                        Ended.Error = Error;
                        Failed.push_back({.Track = Track, .bFailed = true, .Error = Error});
                    }
                }
                Step = Batch;
                Step.VideoId = Track.VideoId;
                if (Queue.empty()) {
                    bDrained = true;
                    Final = Batch;
                    Final.bFinished = true;
                    Batch = {};
                }
            }
        }
        if (Ended.State == DownloadState::Queued) {
            Notify(Ended);
            continue;
        }
        if (bDropped) {
            Cache.RemovePartial(Track.VideoId);
            if (Error.empty()) {
                (void)Cache.SetPinned(Track.VideoId, false); // finished in the same moment it was cancelled
            }
        } else if (!Error.empty()) {
            YTM_LOG(LogCache, Warning, "Offline download of a track failed: {}", Error);
        }
        Persist();
        Notify(Ended);
        if (Sinks.OnProgress) {
            Sinks.OnProgress(Step);
            if (bDrained) {
                Sinks.OnProgress(Final);
            }
        }
        if (bDrained) {
            YTM_LOG(LogCache, Info, "Offline download batch done: {} of {} ok", Final.Done - Final.Failed, Final.Total);
            Wake.notify_all(); // WaitIdle
        }
    }
}

} // namespace unsignedhx
