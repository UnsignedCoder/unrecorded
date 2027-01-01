#pragma once
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "engine/Public/Audio/RangeFetcher.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/Stream/StreamResolver.h"

namespace unsignedhx {
    class HttpClient;
    struct DownloadSource;

    /** @brief A resolved stream plus the byte source that reads it. */
    struct OpenedStream {
        /** Ranged, read-ahead byte source for the decoder (keeps itself fresh, see OpenStream). */
        std::shared_ptr<RangeFetcher> Source;
        /** What the first resolve returned (itag, length, loudness, ...). */
        ResolvedStream Stream;
    };

    /**
     * @brief The URL lifecycle policy behind OpenStream, split out so it is testable offline.
     *
     * Holds the current URL and its expiry. `CurrentUrl()` re-resolves first when the URL is
     * within RefreshMargin of expiring (plan 3.5.2, proactive). `ForceRefresh()` re-resolves
     * unconditionally (plan 3.5.4, called by RangeFetcher after a 403/410; the fetcher then
     * retries the same byte range, so playback resumes at the same offset).
     *
     * A refresh is only accepted if it returns the same itag and content length: byte offsets
     * into a different encoding would decode garbage.
     *
     * @note Thread-safe: RangeFetcher calls it from the decoder thread and its read-ahead thread.
     * @see RangeFetcher::SetUrlRefresher
     */
    class StreamUrlLifecycle {
    public:
        /** Re-resolves the stream (normally StreamResolver::Resolve with the same id + quality). */
        using ResolveFn = std::function<Result<ResolvedStream>()>;
        /** Current Unix time (injectable for tests). */
        using ClockFn = std::function<std::int64_t()>;

        /**
         * @param Initial The stream from the first resolve.
         * @param InResolve How to get a fresh URL.
         * @param InRefreshMargin Refresh this long before `expire`.
         * @param InClock Unix-time source; defaults to the system clock.
         */
        StreamUrlLifecycle(ResolvedStream Initial, ResolveFn InResolve, std::chrono::seconds InRefreshMargin, ClockFn InClock = {});

        /** @brief The URL to fetch with now, refreshing it first if it is about to expire. */
        Result<std::string> CurrentUrl();
        /** @brief Re-resolves now (after the server rejected the URL). */
        Result<std::string> ForceRefresh();
        /** @brief Number of successful re-resolves (diagnostics/tests). */
        int GetRefreshCount() const;

    private:
        /** Caller holds Mutex. */
        Result<std::string> RefreshLocked();

        /** Latest accepted stream. */
        ResolvedStream Current;
        /** Re-resolve callback. */
        ResolveFn Resolve;
        /** How early to refresh. */
        std::chrono::seconds RefreshMargin;
        /** Time source. */
        ClockFn Clock;
        /** Successful refreshes. */
        int Refreshes = 0;
        /** Guards everything above. */
        mutable std::mutex Mutex;
    };

    /**
     * @brief Resolves VideoId and returns a RangeFetcher that keeps its URL valid on its own.
     *
     * Wires StreamUrlLifecycle into RangeFetcher: the fetch function asks the lifecycle for the
     * URL (proactive refresh), and the fetcher's UrlRefresher forces a refresh on 403/410.
     *
     * @param Resolver Must outlive the returned source (it is called on refresh).
     * @param Http Used for the media range requests; must outlive the returned source.
     * @param RefreshMargin Re-resolve this long before the URL's `expire` time.
     * @note Blocking (the first resolve); call from a worker thread.
     */
    Result<OpenedStream> OpenStream(StreamResolver& Resolver, HttpClient& Http, const std::string& VideoId, AudioQuality Quality = AudioQuality::Auto,
                                    std::chrono::seconds RefreshMargin = std::chrono::minutes(5));

    /** @brief A whole track in memory, for the audio cache (5.6). */
    struct DownloadedTrack {
        /** The complete MP4 file. */
        std::vector<std::uint8_t> Bytes;
        /** Format it came from (141/140). */
        int Itag = 0;
        /** YouTube's loudness of the track in dB, kept with the cached copy for normalisation. */
        std::optional<double> LoudnessDb;
    };

    /**
     * @brief Resolves and downloads a whole track through the same ranged, self-refreshing
     *        fetcher playback uses (prefetch, 5.6.2).
     * @param Quality Format preference (v22: prefetch uses the stream quality, downloads the download quality).
     * @param MaxBytes Refuse tracks larger than this (a 1-hour mix at 256k is about 115 MB).
     * @note Blocking and cancellable via Token. Low priority: call from the prefetch thread only.
     */
    Result<DownloadedTrack> DownloadStream(StreamResolver& Resolver, HttpClient& Http, const std::string& VideoId, const std::stop_token& Token,
                                           AudioQuality Quality = AudioQuality::Auto, std::uint64_t MaxBytes = 200ull * 1024 * 1024);

    /**
     * @brief Resolves VideoId and opens it as a download source (OfflineDownloader::OpenFn): the
     *        same self-refreshing fetcher, plus the identity of the file (format, size and
     *        googlevideo's `lmt`), so an interrupted download only continues into the same one.
     * @param MaxBytes Refuse tracks larger than this.
     */
    Result<DownloadSource> OpenDownloadSource(StreamResolver& Resolver, HttpClient& Http, const std::string& VideoId, AudioQuality Quality = AudioQuality::Auto,
                                              std::uint64_t MaxBytes = 200ull * 1024 * 1024);

    /** @brief Known, long-lived track the canary resolves by default. */
    inline constexpr const char* CanaryVideoId = "dQw4w9WgXcQ";

    /** @brief What the stream health canary measured. */
    struct CanaryReport {
        /** The resolved stream. */
        ResolvedStream Stream;
        /** Time spent in Resolve (includes base.js/solver preparation on a cold start). */
        std::chrono::milliseconds ResolveTime{0};
        /** Time for the first 64 KB range request. */
        std::chrono::milliseconds FirstBytesTime{0};
    };

    /**
     * @brief Stream health canary (plan 3.7): resolve a known track, fetch its first 64 KB and
     *        a 64 KB window three quarters in.
     *
     * Passes only if googlevideo answers with an MP4 (`ftyp` box) and also serves the deep
     * range (without a PoToken it serves only about the first minute). Any failure means native
     * resolution is broken right now, and the caller should switch to the fallback backend,
     * show the non-blocking banner and log it (see STREAM_RESOLVER.md, breakage playbook).
     *
     * @return The report, or the error that broke the chain (NeedsFallback for a non-MP4 answer).
     */
    Result<CanaryReport> RunStreamCanary(StreamResolver& Resolver, HttpClient& Http, const std::string& VideoId = CanaryVideoId);
} // namespace unsignedhx
