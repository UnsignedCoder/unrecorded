#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "engine/Public/Audio/ByteSource.h"
#include "engine/Public/Cache/PartialDownload.h"
#include "engine/Public/Crypto/AesGcm.h"

namespace unsignedhx {
    /**
     * @brief A track to download, with what a downloads list needs to show it offline (Engine API
     *        v24). The texts are untrusted plain text from YouTube; they are kept in the sealed
     *        inventory only, with the same protection as the video ids.
     */
    struct DownloadTrack {
        /** YouTube video id. */
        std::string VideoId;
        /** Title, as shown when the download was asked for. */
        std::string Title{};
        /** Artists, joined for display. */
        std::string Artists{};
        /** Cover URL (the image cache has it offline once it was shown). */
        std::string Thumbnail{};

        bool operator==(const DownloadTrack&) const = default;
    };

    /** @brief A download that isn't finished: kept in the sealed inventory so it survives a restart. */
    struct QueuedDownload {
        /** What to download. */
        DownloadTrack Track;
        /** It failed: it waits for the user to try again. */
        bool bFailed = false;
        /** Why (our own text). */
        std::string Error{};

        bool operator==(const QueuedDownload&) const = default;
    };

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
        /** YouTube's loudness in dB when stored (finite, within +-100); none for copies cached before it was kept. */
        std::optional<double> LoudnessDb;
        /** Title of an offline download (v24; empty for plain cache and downloads made before). */
        std::string Title;
        /** Its artists, joined for display (v24). */
        std::string Artists;
        /** Its cover URL (v24). */
        std::string Thumbnail;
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
     *   listening history. It also keeps the unfinished downloads (`"queue"`, ADR-0354) and the
     *   title, artists and cover of each download, so they show offline after a restart.
     * - Partial downloads: `<same name>.part` (PartialDownload), kept while their track is queued.
     * - Key: 32 random bytes, DPAPI-protected (user-bound) in KeyFile, written atomically. If it
     *   can't be unsealed (other user/machine, deleted), a new key is created and stale files are wiped.
     * - Startup: a v1 inventory is migrated (pinned tracks re-sealed as v2 under the new name;
     *   unpinned v1 files are dropped, they are only cache), then every `.ytmc`/`.tmp` the inventory
     *   doesn't reference is deleted (crash leftovers, unmappable files), then the cache is evicted
     *   down to MaxBytes.
     * - Eviction: least-recently-played first, never pinned, until the unpinned tracks fit in
     *   MaxBytes, after every Store. Pinned tracks (offline downloads) don't count toward MaxBytes:
     *   the limit is for the cache the app fills on its own (ADR-0240).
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
         * @param MaxBytes Size limit for unpinned tracks (pinned ones don't count).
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
        /** @brief Sum of plaintext sizes, pinned and unpinned. */
        std::uint64_t GetTotalBytes() const;
        /** @brief Sum of plaintext sizes of pinned tracks (offline downloads), which the size limit leaves out. */
        std::uint64_t GetPinnedBytes() const;
        /** @brief The stored loudness of a cached track, if it has one. */
        std::optional<double> GetLoudnessDb(const std::string& VideoId) const;
        /**
         * @brief On-disk path for VideoId (exposed for tests and diagnostics; reveals nothing without the key).
         * @param VideoId Track id.
         */
        Result<std::filesystem::path> GetFilePath(const std::string& VideoId) const;

        // --- Mutations ---
        /** @brief Decrypting byte source for playback; marks the entry as just played. */
        Result<std::shared_ptr<IByteSource>> Open(const std::string& VideoId);
        /**
         * @brief Seals and stores a complete track, then evicts down to the size limit.
         * @param LoudnessDb YouTube's loudness for the track, kept so a cached play is normalised too.
         */
        Result<void> Store(const std::string& VideoId, std::span<const std::uint8_t> Plaintext, int Itag, std::optional<double> LoudnessDb = std::nullopt);
        /** @brief Marks a cached track as an offline download (or releases it, which then counts toward the size limit). */
        Result<void> SetPinned(const std::string& VideoId, bool bPinned);
        /**
         * @brief Pins a cached track as the finished download of Track: keeps its title, artists
         *        and cover, takes it out of the saved queue and deletes its partial file.
         */
        Result<void> PinDownload(const DownloadTrack& Track);
        /** @brief Replaces the saved download queue. Partial files of tracks no longer in it are deleted. */
        Result<void> SetDownloadQueue(std::vector<QueuedDownload> Queue);
        /** @brief The saved download queue, in order. */
        std::vector<QueuedDownload> GetDownloadQueue() const;
        /**
         * @brief Opens the partial download of VideoId for Source (see PartialDownload::Open).
         * @param OutBytes Sized to the whole track; starts with the bytes already on disk.
         */
        Result<std::unique_ptr<PartialDownload>> OpenPartial(const std::string& VideoId, const DownloadSourceId& Source, std::vector<std::uint8_t>& OutBytes);
        /** @brief Deletes the partial download of VideoId, if there is one. */
        void RemovePartial(const std::string& VideoId);
        /** @brief Deletes every offline download: the files too, so the storage is free again. */
        Result<void> RemoveDownloads();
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
        /** `.part` file name for VideoId (the cache file's name with another extension). */
        Result<std::filesystem::path> PartialFor(const std::string& VideoId) const;
        /** Deletes the partial file of VideoId. Caller holds Mutex. */
        void RemovePartialLocked(const std::string& VideoId);
        /** Deletes `.part` files of tracks the saved queue doesn't hold. Caller holds Mutex. */
        void SweepPartials();
        /** Seals and atomically writes the inventory. Caller holds Mutex. */
        Result<void> SaveInventory() const;
        /** Loads the inventory, migrating a v1 one. Caller holds Mutex. */
        void LoadInventory();
        /** Re-seals one pinned v1 file as v2 under its HMAC name. Caller holds Mutex. */
        Result<void> MigrateLegacyFile(const std::string& VideoId, const std::filesystem::path& LegacyPath);
        /** Deletes `.ytmc`/`.tmp` files the inventory doesn't reference. Caller holds Mutex. */
        void SweepOrphans();
        /** Evicts LRU unpinned tracks until the unpinned ones fit in MaxBytes. Caller holds Mutex. */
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
        /** Unfinished downloads, in order (ADR-0354). */
        std::vector<QueuedDownload> DownloadQueue;
    };
} // namespace unsignedhx
