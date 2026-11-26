#pragma once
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
        std::string VideoId;
        std::uint64_t Bytes = 0;          ///< Plaintext size
        std::int64_t LastPlayedUnix = 0;
        bool bPinned = false;             ///< Offline download: never evicted
        int Itag = 0;                     ///< Source format (141 = 256k AAC, 140 = 128k)
    };

    /**
     * @brief Encrypted on-disk audio cache: played songs, ahead-of-time prefetch, offline pins (doc §4.4).
     *
     * - Files: `<dir>/<sha256(videoId)>.ytmc` (chunked AES-256-GCM, see EncryptedFile). Names reveal nothing.
     * - Inventory: `<dir>/inventory.bin`, the index **itself sealed with AES-GCM**, because a plaintext
     *   list of video ids would leak listening history.
     * - Key: 32 random bytes, DPAPI-protected (user-bound) in KeyFile. If it can't be unsealed
     *   (other user/machine, deleted), a new key is created and stale files are wiped.
     * - Eviction: least-recently-played first, never pinned, down to MaxBytes after every Store.
     *
     * @note Thread-safe. Plaintext never touches disk.
     * @see docs/engine/CACHE_AND_ENCRYPTION.md
     */
    class AudioCacheManager {
    public:
        static Result<std::unique_ptr<AudioCacheManager>> Create(const std::filesystem::path& Directory, const std::filesystem::path& KeyFile,
                                                                 std::uint64_t MaxBytes);

        bool IsCached(const std::string& VideoId) const;
        /** @brief Decrypting byte source for playback; marks the entry as just played. */
        Result<std::shared_ptr<IByteSource>> Open(const std::string& VideoId);
        /** @brief Seals and stores a complete track, then evicts down to the size limit. */
        Result<void> Store(const std::string& VideoId, std::span<const std::uint8_t> Plaintext, int Itag);
        Result<void> SetPinned(const std::string& VideoId, bool bPinned);
        Result<void> Remove(const std::string& VideoId);
        /** @brief Deletes cached tracks (pinned too when bIncludePinned). */
        Result<void> Clear(bool bIncludePinned);
        void SetMaxBytes(std::uint64_t MaxBytes);
        std::vector<CacheEntry> GetInventory() const;
        std::uint64_t GetTotalBytes() const;

    private:
        AudioCacheManager() = default;
        std::filesystem::path FileFor(const std::string& VideoId) const;
        Result<void> SaveInventory() const; // caller holds Mutex
        void LoadInventory();               // caller holds Mutex
        void EvictLocked();

        mutable std::mutex Mutex;
        std::filesystem::path Directory;
        std::shared_ptr<const AesGcm> Cipher;
        std::uint64_t MaxBytes = 0;
        std::map<std::string, CacheEntry> Entries; ///< keyed by video id
    };
} // namespace unsignedhx
