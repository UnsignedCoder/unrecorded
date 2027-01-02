#include "engine/Public/Stream/StreamSource.h"

#include <format>

#include "engine/Public/Cache/OfflineDownloader.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Logger.h"

namespace unsignedhx {

StreamUrlLifecycle::StreamUrlLifecycle(ResolvedStream Initial, ResolveFn InResolve, const std::chrono::seconds InRefreshMargin, ClockFn InClock)
    : Current(std::move(Initial)), Resolve(std::move(InResolve)), RefreshMargin(InRefreshMargin), Clock(std::move(InClock)) {
    if (!Clock) {
        Clock = [] { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); };
    }
}

Result<std::string> StreamUrlLifecycle::CurrentUrl() {
    std::scoped_lock Lock(Mutex);
    // expire = 0 means YouTube didn't say; rely on the 403 path alone then.
    if (Current.ExpiresAtUnix == 0 || Clock() + RefreshMargin.count() < Current.ExpiresAtUnix) {
        return Current.Url;
    }
    YTM_LOG(LogStream, Info, "Stream URL expires in under {} s; re-resolving ahead of time", RefreshMargin.count());
    Result<std::string> Fresh = RefreshLocked();
    if (!Fresh) {
        // The old URL may still have a few seconds left: use it, and let the 403 path retry.
        YTM_LOG(LogStream, Warning, "Proactive re-resolve failed ({}); keeping the current URL", Fresh.error().ToString());
        return Current.Url;
    }
    return Fresh;
}

Result<std::string> StreamUrlLifecycle::ForceRefresh() {
    std::scoped_lock Lock(Mutex);
    return RefreshLocked();
}

int StreamUrlLifecycle::GetRefreshCount() const {
    std::scoped_lock Lock(Mutex);
    return Refreshes;
}

Result<std::string> StreamUrlLifecycle::RefreshLocked() {
    if (!Resolve) {
        return MakeError(ErrorCode::InvalidState, "no resolver to refresh the stream URL");
    }
    Result<ResolvedStream> Fresh = Resolve();
    if (!Fresh) {
        return std::unexpected(Fresh.error());
    }
    // Byte offsets are only meaningful within the same encoding.
    if (Fresh->Itag != Current.Itag || (Current.ContentLength != 0 && Fresh->ContentLength != Current.ContentLength)) {
        return MakeError(ErrorCode::InvalidState, std::format("re-resolved stream changed format (itag {} -> {}, {} -> {} bytes)", Current.Itag, Fresh->Itag,
                                                              Current.ContentLength, Fresh->ContentLength));
    }
    Current = std::move(*Fresh);
    ++Refreshes;
    return Current.Url;
}

Result<OpenedStream> OpenStream(StreamResolver& Resolver, HttpClient& Http, const std::string& VideoId, const AudioQuality Quality,
                                const std::chrono::seconds RefreshMargin) {
    Result<ResolvedStream> First = Resolver.Resolve(VideoId, Quality);
    if (!First) {
        return std::unexpected(First.error());
    }
    if (First->ContentLength == 0) {
        // RangeFetcher needs the total length to plan chunks.
        return MakeError(ErrorCode::NeedsFallback, "stream has no content length");
    }
    auto Lifecycle = std::make_shared<StreamUrlLifecycle>(*First, [&Resolver, VideoId, Quality] { return Resolver.Resolve(VideoId, Quality); }, RefreshMargin);

    // The fetcher passes its own copy of the URL; we fetch with the lifecycle's instead, which
    // is the same string unless a proactive refresh just replaced it.
    RangeFetcher::FetchFn HttpFetch = RangeFetcher::MakeHttpFetch(Http);
    RangeFetcher::FetchFn Fetch = [Lifecycle, HttpFetch](const std::string&, const std::uint64_t Start, const std::uint64_t End,
                                                         const std::stop_token& Token) -> Result<std::string> {
        Result<std::string> Url = Lifecycle->CurrentUrl();
        if (!Url) {
            return std::unexpected(Url.error());
        }
        return HttpFetch(*Url, Start, End, Token);
    };
    auto Source = std::make_shared<RangeFetcher>(First->Url, First->ContentLength, std::move(Fetch));
    Source->SetUrlRefresher([Lifecycle] { return Lifecycle->ForceRefresh(); });
    return OpenedStream{std::move(Source), std::move(*First)};
}

Result<DownloadedTrack> DownloadStream(StreamResolver& Resolver, HttpClient& Http, const std::string& VideoId, const std::stop_token& Token,
                                       const AudioQuality Quality, const std::uint64_t MaxBytes) {
    Result<OpenedStream> Opened = OpenStream(Resolver, Http, VideoId, Quality);
    if (!Opened) {
        return std::unexpected(Opened.error());
    }
    const std::uint64_t Total = Opened->Stream.ContentLength;
    if (Total > MaxBytes) {
        return MakeError(ErrorCode::InvalidArgument, std::format("track too large to cache ({} bytes)", Total));
    }
    DownloadedTrack Out;
    Out.Itag = Opened->Stream.Itag;
    Out.LoudnessDb = Opened->Stream.LoudnessDb;
    Out.Bytes.resize(static_cast<std::size_t>(Total));
    std::uint64_t Offset = 0;
    while (Offset < Total) {
        if (Token.stop_requested()) {
            return MakeError(ErrorCode::Cancelled, "download cancelled");
        }
        const std::size_t Want = static_cast<std::size_t>(std::min<std::uint64_t>(Total - Offset, 1024 * 1024));
        Result<std::size_t> Got = Opened->Source->ReadAt(Offset, std::span<std::byte>(reinterpret_cast<std::byte*>(Out.Bytes.data() + Offset), Want));
        if (!Got) {
            return std::unexpected(Got.error());
        }
        if (*Got == 0) {
            return MakeError(ErrorCode::IoError, "stream ended early");
        }
        Offset += *Got;
    }
    return Out;
}

Result<DownloadSource> OpenDownloadSource(StreamResolver& Resolver, HttpClient& Http, const std::string& VideoId, const AudioQuality Quality,
                                          const std::uint64_t MaxBytes) {
    Result<OpenedStream> Opened = OpenStream(Resolver, Http, VideoId, Quality);
    if (!Opened) {
        return std::unexpected(Opened.error());
    }
    const ResolvedStream& Stream = Opened->Stream;
    if (Stream.ContentLength > MaxBytes) {
        return MakeError(ErrorCode::InvalidArgument, std::format("track too large to cache ({} bytes)", Stream.ContentLength));
    }
    std::string Version = StreamParsing::GetQueryParam(Stream.Url, "lmt");
    if (Version.size() > 64) {
        Version.clear(); // not a timestamp; the downloader's byte check still applies
    }
    return DownloadSource{.Id = {.Itag = Stream.Itag, .TotalBytes = Stream.ContentLength, .Version = std::move(Version)},
                          .LoudnessDb = Stream.LoudnessDb,
                          .Read = [Source = Opened->Source](const std::uint64_t Offset, const std::span<std::byte> Out) { return Source->ReadAt(Offset, Out); }};
}

Result<CanaryReport> RunStreamCanary(StreamResolver& Resolver, HttpClient& Http, const std::string& VideoId) {
    using Clock = std::chrono::steady_clock;
    const auto Ms = [](Clock::duration D) { return std::chrono::duration_cast<std::chrono::milliseconds>(D); };
    CanaryReport Report;
    const auto ResolveStart = Clock::now();
    Result<ResolvedStream> Stream = Resolver.Resolve(VideoId);
    Report.ResolveTime = Ms(Clock::now() - ResolveStart);
    if (!Stream) {
        YTM_LOG(LogStream, Error, "Stream canary: resolve failed: {}", Stream.error().ToString());
        return std::unexpected(Stream.error());
    }
    Report.Stream = std::move(*Stream);

    const auto FetchStart = Clock::now();
    Result<std::string> Head = RangeFetcher::MakeHttpFetch(Http)(Report.Stream.Url, 0, 65535, std::stop_token{});
    Report.FirstBytesTime = Ms(Clock::now() - FetchStart);
    if (!Head) {
        YTM_LOG(LogStream, Error, "Stream canary: media request failed: {}", Head.error().ToString());
        return std::unexpected(Head.error());
    }
    if (Head->size() < 8 || Head->compare(4, 4, "ftyp") != 0) {
        YTM_LOG(LogStream, Error, "Stream canary: media answer is not an MP4 ({} bytes)", Head->size());
        return MakeError(ErrorCode::NeedsFallback, "stream canary: googlevideo did not return MP4 data");
    }
    // Without a GVS PoToken googlevideo serves only about the first minute and 403s after it,
    // so a healthy head proves little. Probe deep into the file too (ADR-0017).
    if (Report.Stream.ContentLength > 4 * 65536) {
        const std::uint64_t Deep = Report.Stream.ContentLength * 3 / 4;
        Result<std::string> Tail = RangeFetcher::MakeHttpFetch(Http)(Report.Stream.Url, Deep, Deep + 65535, std::stop_token{});
        if (!Tail) {
            YTM_LOG(LogStream, Error, "Stream canary: deep range rejected ({}); stream is cut off early (PoToken enforced?)", Tail.error().ToString());
            return MakeError(ErrorCode::NeedsFallback, "stream canary: only the start of the stream is served (" + Tail.error().ToString() + ")",
                             Tail.error().HttpStatus);
        }
    }
    YTM_LOG(LogStream, Info, "Stream canary OK: itag {}, resolve {} ms, first bytes {} ms", Report.Stream.Itag, Report.ResolveTime.count(),
            Report.FirstBytesTime.count());
    return Report;
}

} // namespace unsignedhx
