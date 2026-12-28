#pragma once
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "engine/Public/Audio/ByteSource.h"
#include "engine/Public/Crypto/AesGcm.h"

namespace unsignedhx {
    /**
     * @brief `.ytmc` v2: chunked AES-256-GCM container for cached audio (random-access decrypt).
     *
     * Layout:
     * ```
     * Header (28 B): "YTMC" | version u8=2 | 3 B reserved | chunk_size u32 LE | plaintext_size u64 LE | nonce_prefix 8 B
     * Chunk i:       ciphertext (chunk_size, last may be shorter) | tag 16 B
     * ```
     * - Nonce(i) = nonce_prefix || u32 BE i. The prefix is random per file, so nonces never repeat under the cache key.
     * - AAD(i)   = header || u32 BE i || is_last u8 || u16 BE len(id) || id. Chunks can't be reordered or moved
     *   between files, truncation is detected (only the real last chunk is sealed with is_last=1), and the
     *   file is **bound to its video id**: a file renamed or copied over another track's name fails
     *   authentication (M6 finding; v1 had no id in the AAD).
     * - The header carries the magic and version, so the AAD also pins the format version.
     *
     * v1 files (no id in the AAD) are only readable with bAllowLegacyV1, used once to migrate
     * pinned downloads (AudioCacheManager).
     *
     * Plaintext never touches disk: Write seals in memory and writes through AtomicFileWriter.
     * @see docs/engine/CACHE_AND_ENCRYPTION.md, ADR-0015
     */
    namespace EncryptedFile {
        /** Default plaintext bytes per GCM chunk. */
        inline constexpr std::uint32_t DefaultChunkBytes = 64 * 1024;
        /** Fixed header size. */
        inline constexpr std::size_t HeaderBytes = 28;
        /** Version written by Write(). */
        inline constexpr std::uint8_t CurrentVersion = 2;
        /** Longest id that can be bound (u16 length prefix; video ids are 11 chars). */
        inline constexpr std::size_t MaxBoundIdBytes = 1024;
        /** Most chunks a file can have: the nonce and the AAD carry the index as a u32. */
        inline constexpr std::uint64_t MaxChunks = 1ull << 32;

        /**
         * @brief Number of chunks for PlainBytes at ChunkBytes per chunk (an empty file is one chunk).
         * @return InvalidArgument for a zero chunk size or more than MaxChunks chunks: past 2^32 the
         *         u32 index would wrap and repeat a nonce under the same key (ADR-0238).
         */
        Result<std::uint64_t> ChunkCount(std::uint64_t PlainBytes, std::uint32_t ChunkBytes);

        /**
         * @brief Seals Plaintext into Path (temp file, flush, atomic replace).
         * @param Path Destination `.ytmc`.
         * @param Cipher Cache cipher.
         * @param BoundId Identity bound into every chunk's AAD (the video id).
         * @param Plaintext Whole track.
         * @param ChunkBytes Plaintext per chunk (>= 4096).
         */
        Result<void> Write(const std::filesystem::path& Path, const AesGcm& Cipher, std::string_view BoundId, std::span<const std::uint8_t> Plaintext,
                           std::uint32_t ChunkBytes = DefaultChunkBytes);
    } // namespace EncryptedFile

    /**
     * @brief IByteSource that decrypts a `.ytmc` file on demand (decoder reads -> decrypted chunks).
     *
     * Keeps a small cache of decrypted chunks (default 8 = 512 KiB) in memory only.
     * Any authentication failure surfaces as CryptoError: a tampered or swapped file is never played.
     *
     * @note Thread-safe: ReadAt serialises on Mutex.
     */
    class EncryptedByteSource final : public IByteSource {
    public:
        /**
         * @brief Opens and validates the header.
         * @param Path The `.ytmc` file.
         * @param Cipher Cache cipher (shared with the manager).
         * @param BoundId Id the file must have been sealed for (checked by every chunk's tag).
         * @param bAllowLegacyV1 Accept v1 files (no id binding). Migration only.
         */
        static Result<std::shared_ptr<EncryptedByteSource>> Open(const std::filesystem::path& Path, std::shared_ptr<const AesGcm> Cipher,
                                                                 std::string_view BoundId, bool bAllowLegacyV1 = false);

        /** @copydoc IByteSource::ReadAt */
        Result<std::size_t> ReadAt(std::uint64_t Offset, std::span<std::byte> Out) override;
        /** @copydoc IByteSource::Size */
        std::optional<std::uint64_t> Size() const override { return PlainSize; }

    private:
        EncryptedByteSource() = default;
        /** Decrypts (or returns the cached) chunk Index. Caller holds Mutex. */
        Result<const std::vector<std::uint8_t>*> Chunk(std::uint64_t Index);

        /** Guards every member below. */
        std::mutex Mutex;
        /** Open file. */
        std::ifstream File;
        /** Cache cipher. */
        std::shared_ptr<const AesGcm> Cipher;
        /** Raw header (part of every AAD). */
        std::vector<std::uint8_t> Header;
        /** Id bound into the AAD (v2). */
        std::string BoundId;
        /** Format version from the header (1 or 2). */
        std::uint8_t Version = EncryptedFile::CurrentVersion;
        /** Plaintext bytes per chunk. */
        std::uint32_t ChunkBytes = 0;
        /** Total plaintext bytes. */
        std::uint64_t PlainSize = 0;
        /** Number of chunks. */
        std::uint64_t ChunkCount = 0;
        /** Decrypted chunk cache, by index. */
        std::unordered_map<std::uint64_t, std::vector<std::uint8_t>> Decrypted;
        /** Chunk cache order, oldest first. */
        std::vector<std::uint64_t> Lru;
    };
} // namespace unsignedhx
