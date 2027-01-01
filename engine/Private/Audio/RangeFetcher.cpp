#include "engine/Public/Audio/RangeFetcher.h"

#include <algorithm>
#include <cstring>
#include <format>

#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Net/HttpClient.h"

namespace unsignedhx {

RangeFetcher::RangeFetcher(std::string InUrl, const std::uint64_t InTotalBytes, FetchFn InFetch, Options InOptions)
    : Url(std::move(InUrl)), TotalBytes(InTotalBytes), Fetch(std::move(InFetch)), Opts(InOptions) {
    Opts.ChunkBytes = std::clamp<std::uint64_t>(Opts.ChunkBytes, 16 * 1024, 10ull * 1024 * 1024);
    ReadAhead = std::jthread([this](std::stop_token Token) { ReadAheadLoop(Token); });
}

RangeFetcher::~RangeFetcher() {
    ReadAhead.request_stop();
    Cv.notify_all();
}

void RangeFetcher::SetUrlRefresher(UrlRefresher InRefresher) {
    std::scoped_lock Lock(Mutex);
    Refresher = std::move(InRefresher);
}

void RangeFetcher::SetChunkObserver(ChunkObserver InObserver) {
    std::scoped_lock Lock(Mutex);
    Observer = std::move(InObserver);
}

std::uint64_t RangeFetcher::GetRequestCount() const {
    std::scoped_lock Lock(Mutex);
    return Requests;
}

std::vector<std::pair<std::uint64_t, std::uint64_t>> RangeFetcher::GetBufferedRanges() const {
    std::scoped_lock Lock(Mutex);
    std::vector<std::pair<std::uint64_t, std::uint64_t>> Merged;
    for (const auto& [Start, End] : EverFetched) {
        if (!Merged.empty() && Merged.back().second >= Start) {
            Merged.back().second = std::max(Merged.back().second, End);
        } else {
            Merged.emplace_back(Start, End);
        }
    }
    return Merged;
}

Result<std::string> RangeFetcher::FetchChunk(const std::uint64_t Index, const std::stop_token& Token) {
    const std::uint64_t Start = Index * Opts.ChunkBytes;
    const std::uint64_t End = std::min(Start + Opts.ChunkBytes, TotalBytes) - 1;
    std::string CurrentUrl;
    {
        std::scoped_lock Lock(Mutex);
        CurrentUrl = Url;
        ++Requests;
    }
    Result<std::string> Bytes = Fetch(CurrentUrl, Start, End, Token);
    if (!Bytes && (Bytes.error().HttpStatus == 403 || Bytes.error().HttpStatus == 410)) {
        // Signed googlevideo URLs expire: re-resolve once and retry.
        UrlRefresher Refresh;
        {
            std::scoped_lock Lock(Mutex);
            Refresh = Refresher;
        }
        if (Refresh) {
            YTM_LOG(LogAudio, Info, "Stream URL rejected (HTTP {}); refreshing and retrying chunk {}", Bytes.error().HttpStatus, Index);
            if (Result<std::string> Fresh = Refresh(); Fresh) {
                {
                    std::scoped_lock Lock(Mutex);
                    Url = *Fresh;
                    ++Requests;
                }
                Bytes = Fetch(*Fresh, Start, End, Token);
            }
        }
    }
    if (Bytes && Bytes->size() != End - Start + 1) {
        return MakeError(ErrorCode::IoError, std::format("short range response: got {} of {} bytes", Bytes->size(), End - Start + 1));
    }
    return Bytes;
}

Result<void> RangeFetcher::EnsureChunk(const std::uint64_t Index, const std::stop_token& Token) {
    {
        std::unique_lock Lock(Mutex);
        // Another thread (read-ahead) may already be fetching it: wait instead of duplicating.
        // A stop while waiting leaves the chunk to that thread: its in-flight mark is not ours to
        // erase, and fetching it here too would repeat the request (ADR-0235).
        if (!Cv.wait(Lock, Token, [&] { return !InFlight.contains(Index); })) {
            return MakeError(ErrorCode::Cancelled, "stopped while another thread fetched the chunk");
        }
        if (Chunks.contains(Index)) {
            return {};
        }
        InFlight.insert(Index);
    }
    Result<std::string> Bytes = FetchChunk(Index, Token);
    ChunkObserver Notify;
    std::string ObserverCopy;
    {
        // Publish atomically: leaving InFlight and entering Chunks must be one step, or a
        // waiter woken in between sees neither and fetches the chunk again (race found by a
        // 20x repeat run: duplicate requests and double cache writes).
        std::scoped_lock Lock(Mutex);
        InFlight.erase(Index);
        if (Bytes) {
            const std::uint64_t Start = Index * Opts.ChunkBytes;
            EverFetched.emplace(Start, Start + Bytes->size());
            Notify = Observer;
            if (Notify) {
                ObserverCopy = *Bytes; // the resident chunk may be evicted while the observer runs
            }
            Chunks.emplace(Index, std::move(*Bytes));
        }
    }
    Cv.notify_all();
    if (!Bytes) {
        return std::unexpected(Bytes.error());
    }
    if (Notify) {
        Notify(Index * Opts.ChunkBytes, ObserverCopy);
    }
    return {};
}

void RangeFetcher::EvictFarChunks(const std::uint64_t CurrentIndex) {
    // Caller holds Mutex. Keep [Current - KeepBehind, Current + ReadAhead].
    for (auto It = Chunks.begin(); It != Chunks.end();) {
        const bool bTooFarBehind = It->first + static_cast<std::uint64_t>(Opts.KeepBehindChunks) < CurrentIndex;
        const bool bTooFarAhead = It->first > CurrentIndex + static_cast<std::uint64_t>(Opts.ReadAheadChunks) + 1;
        It = (bTooFarBehind || bTooFarAhead) ? Chunks.erase(It) : std::next(It);
    }
}

Result<std::size_t> RangeFetcher::ReadAt(const std::uint64_t Offset, const std::span<std::byte> Out) {
    if (Offset >= TotalBytes || Out.empty()) {
        return std::size_t{0};
    }
    std::size_t Copied = 0;
    std::uint64_t Position = Offset;
    while (Copied < Out.size() && Position < TotalBytes) {
        const std::uint64_t Index = Position / Opts.ChunkBytes;
        {
            std::scoped_lock Lock(Mutex);
            ReadIndex = Index;
            bReadStarted = true;
        }
        Cv.notify_all(); // wake read-ahead for the new position
        if (Result<void> Ready = EnsureChunk(Index, {}); !Ready) {
            if (Copied > 0) {
                break; // return what we have; the next call surfaces the error
            }
            return std::unexpected(Ready.error());
        }
        std::scoped_lock Lock(Mutex);
        const std::string& Chunk = Chunks.at(Index);
        const std::uint64_t InChunk = Position - Index * Opts.ChunkBytes;
        const std::size_t N = static_cast<std::size_t>(std::min<std::uint64_t>(Chunk.size() - InChunk, Out.size() - Copied));
        std::memcpy(Out.data() + Copied, Chunk.data() + InChunk, N);
        Copied += N;
        Position += N;
        EvictFarChunks(Index);
    }
    return Copied;
}

void RangeFetcher::ReadAheadLoop(const std::stop_token Token) {
    while (!Token.stop_requested()) {
        std::uint64_t Next = UINT64_MAX;
        {
            std::unique_lock Lock(Mutex);
            const auto FindMissing = [&] {
                // Nothing before the first ReadAt: the owner sets the refresher and the chunk
                // observer right after construction, and a chunk fetched before that would never
                // reach the write-through cache (the observer missed it; the test flaked on it).
                if (!bReadStarted) {
                    return false;
                }
                for (std::uint64_t I = ReadIndex; I <= ReadIndex + static_cast<std::uint64_t>(Opts.ReadAheadChunks) && I < ChunkCount(); ++I) {
                    if (!Chunks.contains(I) && !InFlight.contains(I)) {
                        Next = I;
                        return true;
                    }
                }
                return false;
            };
            Cv.wait(Lock, Token, FindMissing);
        }
        if (Token.stop_requested() || Next == UINT64_MAX) {
            return;
        }
        if (Result<void> Got = EnsureChunk(Next, Token); !Got && !Token.stop_requested()) {
            YTM_LOG(LogAudio, Warning, "Read-ahead of chunk {} failed: {}", Next, Got.error().ToString());
            std::unique_lock Lock(Mutex);
            Cv.wait_for(Lock, Token, std::chrono::seconds(1), [] { return false; }); // back off before retrying
        }
    }
}

RangeFetcher::FetchFn RangeFetcher::MakeHttpFetch(HttpClient& Http) {
    return [&Http](const std::string& BaseUrl, const std::uint64_t Start, const std::uint64_t EndInclusive, const std::stop_token& Token) -> Result<std::string> {
        HttpRequest Request;
        Request.Url = std::format("{}{}range={}-{}", BaseUrl, BaseUrl.find('?') == std::string::npos ? '?' : '&', Start, EndInclusive);
        Request.Timeout = std::chrono::seconds(20);
        Request.MaxResponseBytes = EndInclusive - Start + 1 + 1024;
        Result<HttpResponse> Response = Http.Send(Request, Token);
        if (!Response) {
            return std::unexpected(Response.error());
        }
        if (Response->Status != 200 && Response->Status != 206) {
            return MakeError(ErrorCode::HttpError, "media range request failed", static_cast<int>(Response->Status));
        }
        return std::move(Response->Body);
    };
}

} // namespace unsignedhx
