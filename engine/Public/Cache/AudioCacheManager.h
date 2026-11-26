#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "engine/Public/Audio/ByteSource.h"
#include "engine/Public/Crypto/AesGcm.h"

namespace unsignedhx {
    /** @brief One cached track (inventory row). */
    struct CacheEntry {
        /** YouTube video id. */
        std::string VideoId;
        /** Plaintext size in bytes. */
        std::uint64_t Bytes = 0;
        /** Last play (or store) time, Unix seconds; drives LRU eviction. */
        std::int64_t LastPlayedUnix = 0;
        /** Offline download: never evicted, migrated across format changes. */
        bool bPinned = false;
        /** Source format (141 = 256k AAC, 140 = 128k). */
        int Itag = 0;
    };

    /**
     * @brief Encrypted on-disk audio cache: played songs, ahead-of-time prefetch, offline pins (doc §4.4).
     *
     * - Files: `<dir>/<hex(HMAC-SHA256(NameKey, videoId))>.ytmc` (chunked AES-256-GCM v2, see
     *   EncryptedFile). NameKey = HMAC-SHA256(cache key, "ytm-desktop.cache.name.v1"), so without
     *   the DPAPI-protected key nobody can test "is track X cached?" by hashing a video id (the
     *   v1 SHA256(videoId) names allowed exactly that). The video id is also bound into the GCM
     *   AAD, so a file renamed onto another track's name fails authentication.
     * - Inventory: `<dir>/inventory.bin`, a JSON document `{"format":2,"entries":[...]}` sealed with
     *   AES-GCM (AAD "ytm-desktop.inventory.v2"), because a plaintext list of video ids would leak
     *   listening history.
     * - Key: 32 random bytes, DPAPI-protected (user-bound) in KeyFile, written atomically. If it
     *   can't be unsealed (other user/machine, deleted), a new key is created and stale files are wiped.
     * - Startup: a v1 inventory is migrated (pinned tracks re-sealed as v2 under the new name;
     *   unpinned v1 files are dropped, they are only cache), then every `.ytmc`/`.tmp` the inventory
     *   doesn't reference is deleted (crash leftovers, unmappable files), then the cache is evicted
     *   down to MaxBytes.
     * - Eviction: least-recently-played first, never pinned, down to MaxBytes after every Store.
     *
     * @note Thread-safe: every public call takes Mutex. Plaintext never touches disk.
     * @see docs/engine/CACHE_AND_ENCRYPTION.md
     */
    class AudioCacheManager {
    public:
        /**
         * @brief Opens (or creates) the cache, migrating, sweeping and trimming it.
         * @param Directory Cache folder (created if missing).
         * @param KeyFile DPAPI-protected key blob.
         * @param MaxBytes Size limit for unpinned tracks.
         */
        static Result<std::unique_ptr<AudioCacheManager>> Create(const std::filesystem::path& Directory, const std::filesystem::path& KeyFile,
                                                                 std::uint64_t MaxBytes);
        /** @brief Wipes the name key from memory. */
        ~AudioCacheManager();
        AudioCacheManager(const AudioCacheManager&) = delete;
        AudioCacheManager& operator=(const AudioCacheManager&) = delete;

        // --- Queries ---
        /** @brief True if VideoId is in the inventory. */
        bool IsCached(const std::string& VideoId) const;
        /** @brief True if VideoId is cached and pinned (an offline download). */
        bool IsPinned(const std::string& VideoId) const;
        /** @brief Copy of every inventory row. */
        std::vector<CacheEntry> GetInventory() const;
        /** @brief Sum of plaintext sizes. */
        std::uint64_t GetTotalBytes() const;
        /**
         * @brief On-disk path for VideoId (exposed for tests and diagnostics; reveals nothing without the key).
         * @param VideoId Track id.
         */
        Result<std::filesystem::path> GetFilePath(const std::string& VideoId) const;

        // --- Mutations ---
        /** @brief Decrypting byte source for playback; marks the entry as just played. */
        Result<std::shared_ptr<IByteSource>> Open(const std::string& VideoId);
        /** @brief Seals and stores a complete track, then evicts down to the size limit. */
        Result<void> Store(const std::string& VideoId, std::span<const std::uint8_t> Plaintext, int Itag);
        /** @brief Marks a cached track as an offline download (or releases it). */
        Result<void> SetPinned(const std::string& VideoId, bool bPinned);
        /** @brief Deletes one cached track. */
        Result<void> Remove(const std::string& VideoId);
        /** @brief Deletes cached tracks (pinned too when bIncludePinned). */
        Result<void> Clear(bool bIncludePinned);
        /** @brief Changes the size limit and evicts immediately. */
        void SetMaxBytes(std::uint64_t MaxBytes);

    private:
        AudioCacheManager() = default;
        /** HMAC file name for VideoId. */
        Result<std::filesystem::path> FileFor(const std::string& VideoId) const;
        /** Seals and atomically writes the inventory. Caller holds Mutex. */
        Result<void> SaveInventory() const;
        /** Loads the inventory, migrating a v1 one. Caller holds Mutex. */
        void LoadInventory();
        /** Re-seals one pinned v1 file as v2 under its HMAC name. Caller holds Mutex. */
        Result<void> MigrateLegacyFile(const std::string& VideoId, const std::filesystem::path& LegacyPath);
        /** Deletes `.ytmc`/`.tmp` files the inventory doesn't reference. Caller holds Mutex. */
        void SweepOrphans();
        /** Evicts LRU unpinned tracks down to MaxBytes. Caller holds Mutex. */
        void EvictLocked();

        /** Guards every member below. */
        mutable std::mutex Mutex;
        /** Cache folder. */
        std::filesystem::path Directory;
        /** AES-256-GCM with the cache key (shared with open byte sources). */
        std::shared_ptr<const AesGcm> Cipher;
        /** HMAC key for file names, derived from the cache key. */
        std::array<std::uint8_t, 32> NameKey{};
        /** Size limit for unpinned tracks. */
        std::uint64_t MaxBytes = 0;
        /** Inventory, keyed by video id. */
        std::map<std::string, CacheEntry> Entries;
    };
} // namespace unsignedhx
