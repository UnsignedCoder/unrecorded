#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <list>
#include <mutex>
#include <stop_token>
#include <string>
#include <unordered_map>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief Artwork cache: memory LRU over a disk LRU over the network (plan 5.8).
     *
     * - URLs are rewritten to the requested size (`=w544-h544` style for googleusercontent).
     * - **Host allowlist:** only Google image CDNs (googleusercontent.com, ytimg.com,
     *   ggpht.com) over https. Anything else is refused, so the cache can't be turned into a
     *   fetch-anything proxy (e.g. by a QML skin, Phase 6.7).
     * - Thumbnails are public images and are stored unencrypted (unlike audio), named by
     *   SHA-256 of the sized URL.
     * - Disk cap: construction deletes crash-leftover `.tmp` files and trims to MaxDiskBytes;
     *   every insert adds to a running total and trims again once it passes the cap.
     *
     * @note Thread-safe: Mutex guards the memory LRU, DiskMutex the disk total and trimming.
     *       Get() blocks on the network on a miss: call it from workers (the Qt ImageProvider
     *       runs it async).
     */
    class ThumbnailCache {
    public:
        /** Network fetch (injectable for tests): returns the body bytes. */
        using FetchFn = std::function<Result<std::string>(const std::string& Url, const std::stop_token&)>;

        ThumbnailCache(std::filesystem::path InDirectory, FetchFn InFetch, std::uint64_t InMaxDiskBytes = 200ull * 1024 * 1024,
                       std::size_t InMaxMemoryBytes = 32 * 1024 * 1024);

        /** @brief Image bytes for Url at SizePx (0 = as given). */
        Result<std::string> Get(const std::string& Url, int SizePx, const std::stop_token& Token = {});
        /**
         * @brief True if Get(Url, SizePx) would answer from memory or disk, without fetching
         *        (ADR-0213: the engine keeps a signed URL in its page caches only while its picture is held).
         */
        bool Holds(const std::string& Url, int SizePx) const;

        /** @brief Rewrites googleusercontent/ggpht size params (`=w60-h60-l90-rj` → `=w{S}-h{S}-l90-rj`). Public for tests. */
        static std::string SizedUrl(const std::string& Url, int SizePx);
        /** @brief Allowlist check. Public for tests. */
        static bool IsAllowedHost(const std::string& Url);

        /** @brief Trims the disk cache to the size cap (least recently used first). */
        void TrimDisk();

        /** @brief Bytes of `.img` files on disk, as last counted plus inserts since (for tests). */
        std::uint64_t GetDiskBytes() const;

    private:
        /** Recounts and trims the disk cache. Caller holds DiskMutex. */
        void TrimDiskLocked();

        /** Cache folder. */
        std::filesystem::path Directory;
        /** Network fetch. */
        FetchFn Fetch;
        /** Disk cap in bytes. */
        std::uint64_t MaxDiskBytes;
        /** Memory cap in bytes. */
        std::size_t MaxMemoryBytes;

        /** Guards DiskBytes and serialises trimming. */
        mutable std::mutex DiskMutex;
        /** Running total of `.img` bytes on disk. */
        std::uint64_t DiskBytes = 0;

        /** Guards the memory LRU below. */
        mutable std::mutex Mutex;
        std::list<std::string> MemoryOrder; ///< front = most recent
        std::unordered_map<std::string, std::pair<std::string, std::list<std::string>::iterator>> Memory;
        std::size_t MemoryBytes = 0;
    };
} // namespace unsignedhx
