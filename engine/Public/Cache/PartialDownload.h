#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Crypto/AesGcm.h"

namespace unsignedhx {
    /** @brief Which exact file a download is copying. A resume continues only into the same one. */
    struct DownloadSourceId {
        /** Source format (141, 140, ...). */
        int Itag = 0;
        /** Size of the whole file. */
        std::uint64_t TotalBytes = 0;
        /** The server's version of the file (googlevideo's `lmt`, when it was last encoded); empty if unknown. */
        std::string Version;

        bool operator==(const DownloadSourceId&) const = default;
    };

    /**
     * @brief The part of an offline download that is already on disk (`.part`), encrypted, so a
     *        download cut off by a lost network, a stopped job or a killed process continues
     *        instead of starting over (ADR-0354).
     *
     * Layout:
     * ```
     * Header (28 B):  "YTMP" | version u8=1 | 3 B reserved | salt 16 B | meta_length u32 LE
     * Meta:           nonce 12 B | ciphertext (JSON {itag,total,version}) | tag 16 B
     * Record i:       nonce 12 B | ciphertext (RecordBytes, the last may be shorter) | tag 16 B
     * ```
     * - AAD = label || salt || u32 BE index (0xFFFFFFFF for the meta) || u16 BE len(id) || id:
     *   a record can't be moved within the file, to another file, or to another track.
     * - Every record has its own random nonce. Unlike a `.ytmc`, a record can be written twice (a
     *   torn one is cut off and fetched again), and a counter nonce would then repeat.
     * - Open() authenticates every record. The first torn or changed one ends the usable part:
     *   it and everything after it is cut off.
     *
     * The audio cache owns the files (AudioCacheManager::OpenPartial). Plaintext never touches disk.
     * @note Not thread-safe: one download uses it at a time.
     * @see docs/engine/CACHE_AND_ENCRYPTION.md
     */
    class PartialDownload {
    public:
        /** Plaintext bytes per record. */
        static constexpr std::size_t RecordBytes = 256 * 1024;

        /**
         * @brief Continues the partial file at Path if it holds Source, else starts a new one.
         * @param Path The `.part` file.
         * @param Cipher Cache cipher.
         * @param VideoId Track the file belongs to (bound into every record).
         * @param Source The file about to be downloaded. Any difference (format, size, version)
         *               discards what is on disk.
         * @param OutBytes Resized to Source.TotalBytes; its first GetBytes() bytes are filled from disk.
         */
        static Result<std::unique_ptr<PartialDownload>> Open(const std::filesystem::path& Path, std::shared_ptr<const AesGcm> Cipher, std::string_view VideoId,
                                                             const DownloadSourceId& Source, std::vector<std::uint8_t>& OutBytes);

        /** @brief Plaintext bytes on disk, from the start of the file. */
        std::uint64_t GetBytes() const { return Bytes; }
        /**
         * @brief Seals and appends the next record (flushed to the OS, so a killed process keeps it).
         * @param Plain RecordBytes long, or shorter for the last record of the file.
         */
        Result<void> Append(std::span<const std::uint8_t> Plain);
        /** @brief Throws the stored bytes away and starts over (the source's bytes turned out different). */
        Result<void> Restart();

    private:
        PartialDownload() = default;
        /** Writes a new header and meta record. */
        Result<void> StartNew();
        /** Reads and authenticates what is on disk. False: nothing usable (another source, damaged, missing). */
        bool Load(std::vector<std::uint8_t>& OutBytes);
        /** AAD of a record. */
        std::vector<std::uint8_t> AadFor(std::uint32_t Index) const;
        /** nonce || ciphertext || tag. */
        Result<std::vector<std::uint8_t>> Seal(std::uint32_t Index, std::span<const std::uint8_t> Plain) const;

        /** The `.part` file. */
        std::filesystem::path Path;
        /** Cache cipher. */
        std::shared_ptr<const AesGcm> Cipher;
        /** Track the file belongs to. */
        std::string VideoId;
        /** What is being downloaded. */
        DownloadSourceId Source;
        /** Random per file. */
        std::array<std::uint8_t, 16> Salt{};
        /** Append handle. */
        std::ofstream Out;
        /** Records on disk. */
        std::uint32_t Records = 0;
        /** Plaintext bytes on disk. */
        std::uint64_t Bytes = 0;
    };
} // namespace unsignedhx
