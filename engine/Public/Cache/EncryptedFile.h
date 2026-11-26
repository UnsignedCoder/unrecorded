#pragma once
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>
#include <vector>

#include "engine/Public/Audio/ByteSource.h"
#include "engine/Public/Crypto/AesGcm.h"

namespace unsignedhx {
    /**
     * @brief `.ytmc` v1: chunked AES-256-GCM container for cached audio (random-access decrypt).
     *
     * Layout:
     * ```
     * Header (28 B): "YTMC" | version u8=1 | 3 B reserved | chunk_size u32 LE | plaintext_size u64 LE | nonce_prefix 8 B
     * Chunk i:       ciphertext (chunk_size, last may be shorter) | tag 16 B
     * ```
     * - Nonce(i) = nonce_prefix || u32 BE i. The prefix is random per file, so nonces never repeat under the cache key.
     * - AAD(i)   = header || u32 BE i || is_last u8. Chunks can't be reordered or moved between files, and
     *   truncation is detected (the real last chunk is the only one sealed with is_last=1).
     *
     * Plaintext never touches disk: WriteEncryptedFile seals in memory and writes atomically.
     * @see docs/engine/CACHE_AND_ENCRYPTION.md, ADR-0015
     */
    namespace EncryptedFile {
        inline constexpr std::uint32_t DefaultChunkBytes = 64 * 1024;
        inline constexpr std::size_t HeaderBytes = 28;

        /** @brief Seals Plaintext into Path (temp file + rename). */
        Result<void> Write(const std::filesystem::path& Path, const AesGcm& Cipher, std::span<const std::uint8_t> Plaintext,
                           std::uint32_t ChunkBytes = DefaultChunkBytes);
    } // namespace EncryptedFile

    /**
     * @brief IByteSource that decrypts a `.ytmc` file on demand (decoder reads → decrypted chunks).
     *
     * Keeps a small cache of decrypted chunks (default 8 = 512 KiB) in memory only.
     * Any authentication failure surfaces as CryptoError: a tampered file is never played.
     */
    class EncryptedByteSource final : public IByteSource {
    public:
        /** @brief Opens and validates the header. */
        static Result<std::shared_ptr<EncryptedByteSource>> Open(const std::filesystem::path& Path, std::shared_ptr<const AesGcm> Cipher);

        Result<std::size_t> ReadAt(std::uint64_t Offset, std::span<std::byte> Out) override;
        std::optional<std::uint64_t> Size() const override { return PlainSize; }

    private:
        EncryptedByteSource() = default;
        Result<const std::vector<std::uint8_t>*> Chunk(std::uint64_t Index);

        std::mutex Mutex;
        std::ifstream File;
        std::shared_ptr<const AesGcm> Cipher;
        std::vector<std::uint8_t> Header;
        std::uint32_t ChunkBytes = 0;
        std::uint64_t PlainSize = 0;
        std::uint64_t ChunkCount = 0;
        std::unordered_map<std::uint64_t, std::vector<std::uint8_t>> Decrypted;
        std::vector<std::uint64_t> Lru;
    };
} // namespace unsignedhx
