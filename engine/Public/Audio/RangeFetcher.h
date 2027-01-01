#pragma once
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "engine/Public/Audio/ByteSource.h"

namespace unsignedhx {
    class HttpClient;

    /**
     * @brief IByteSource over an expiring HTTPS media URL (googlevideo), fetched in chunks with read-ahead.
     *
     * - **Chunking:** fixed-size ranges (default 512 KiB; never over 10 MB per request, which
     *   googlevideo throttles). googlevideo wants the `&range=a-b` query form, not a Range header.
     * - **Read-ahead:** a background thread keeps the next ReadAheadChunks chunks fetched, so
     *   the decoder never waits on the network in steady state. It starts with the first ReadAt,
     *   so a refresher and an observer set right after construction see every request and chunk.
     * - **Expiry:** on HTTP 403/410 it calls the UrlRefresher (Phase 3 re-resolves the stream)
     *   and retries the chunk once.
     * - **Write-through:** OnChunk observers receive every fetched chunk (the Phase 5 audio
     *   cache encrypts them as they arrive).
     *
     * @note Thread-safe. ReadAt blocks only when the needed chunk isn't fetched yet.
     * @see docs/engine/AUDIO_PIPELINE.md, docs/engine/STREAM_RESOLVER.md
     */
    class RangeFetcher final : public IByteSource {
    public:
        /** Performs one ranged GET: returns the bytes [Start, EndInclusive], or an error (HttpStatus set on HTTP failures). */
        using FetchFn = std::function<Result<std::string>(const std::string& Url, std::uint64_t Start, std::uint64_t EndInclusive, const std::stop_token&)>;
        /** Returns a fresh URL after expiry, or an error. */
        using UrlRefresher = std::function<Result<std::string>()>;
        /** Observer for each newly fetched chunk (offset, bytes). Called on the fetching thread. */
        using ChunkObserver = std::function<void(std::uint64_t Offset, const std::string& Bytes)>;

        struct Options {
            std::uint64_t ChunkBytes = 512 * 1024;
            int ReadAheadChunks = 4;
            /** Chunks kept in memory behind the read position (supports small backward seeks). */
            int KeepBehindChunks = 8;
        };

        /**
         * @param InUrl Initial media URL.
         * @param InTotalBytes contentLength from the stream's format metadata.
         * @param InFetch Network call (inject a fake in tests; MakeHttpFetch for real).
         */
        RangeFetcher(std::string InUrl, std::uint64_t InTotalBytes, FetchFn InFetch, Options InOptions);
        RangeFetcher(std::string InUrl, std::uint64_t InTotalBytes, FetchFn InFetch) : RangeFetcher(std::move(InUrl), InTotalBytes, std::move(InFetch), Options{}) {}
        ~RangeFetcher() override;

        RangeFetcher(const RangeFetcher&) = delete;
        RangeFetcher& operator=(const RangeFetcher&) = delete;

        Result<std::size_t> ReadAt(std::uint64_t Offset, std::span<std::byte> Out) override;
        std::optional<std::uint64_t> Size() const override { return TotalBytes; }

        void SetUrlRefresher(UrlRefresher Refresher);
        void SetChunkObserver(ChunkObserver Observer);

        /** @brief Fetched byte ranges, merged, [start, end) (UI seek bar buffered indicator). */
        std::vector<std::pair<std::uint64_t, std::uint64_t>> GetBufferedRanges() const;

        /** @brief Total network requests made (tests and diagnostics). */
        std::uint64_t GetRequestCount() const;

        /** @brief Real network fetch via HttpClient using googlevideo's `&range=` query parameter. */
        static FetchFn MakeHttpFetch(HttpClient& Http);

    private:
        /** Tests drive EnsureChunk with their own stop token (RangeFetcherTests). */
        friend struct RangeFetcherTestAccess;

        /** Ensures a chunk is resident, fetching it if needed (caller must not hold Mutex). */
        Result<void> EnsureChunk(std::uint64_t Index, const std::stop_token& Token);
        /** Fetch with one expiry refresh/retry. Called without Mutex held. */
        Result<std::string> FetchChunk(std::uint64_t Index, const std::stop_token& Token);
        void ReadAheadLoop(std::stop_token Token);
        void EvictFarChunks(std::uint64_t CurrentIndex);
        std::uint64_t ChunkCount() const { return (TotalBytes + Opts.ChunkBytes - 1) / Opts.ChunkBytes; }

        std::string Url;
        const std::uint64_t TotalBytes;
        FetchFn Fetch;
        Options Opts;

        mutable std::mutex Mutex;
        std::condition_variable_any Cv;
        std::map<std::uint64_t, std::string> Chunks;        ///< index -> bytes
        std::set<std::uint64_t> InFlight;                    ///< indexes being fetched
        std::uint64_t ReadIndex = 0;                         ///< chunk the decoder is reading
        bool bReadStarted = false;                           ///< read-ahead waits for the first ReadAt
        std::set<std::pair<std::uint64_t, std::uint64_t>> EverFetched; ///< for buffered ranges
        std::uint64_t Requests = 0;
        UrlRefresher Refresher;
        ChunkObserver Observer;
        std::jthread ReadAhead;
    };
} // namespace unsignedhx
