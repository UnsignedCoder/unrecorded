#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <span>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief Random-access read-only bytes: what the decoder pulls compressed audio from.
     *
     * Implementations:
     * - FileByteSource: local files (tests, cache plaintext never touches disk, see below)
     * - RangeFetcher (Phase 4.1): googlevideo HTTP ranges with read-ahead
     * - EncryptedCacheSource (Phase 5.6): decrypt-on-read from the AES-GCM cache
     *
     * @note ReadAt may be called from the decoder thread while another thread queries
     *       Size(). Implementations are thread-safe.
     */
    class IByteSource {
    public:
        virtual ~IByteSource() = default;

        /**
         * @brief Reads up to Out.size() bytes at Offset.
         * @return Bytes read (0 = end of stream), or an error (network/IO/cancelled).
         * @note May block (network). Never called on the audio callback thread.
         */
        virtual Result<std::size_t> ReadAt(std::uint64_t Offset, std::span<std::byte> Out) = 0;

        /** @brief Total size if known. */
        virtual std::optional<std::uint64_t> Size() const = 0;
    };

    /** @brief IByteSource over a local file. */
    class FileByteSource final : public IByteSource {
    public:
        /** @brief Opens Path for reading; check IsOpen(). */
        explicit FileByteSource(const std::filesystem::path& Path);

        bool IsOpen() const { return File.is_open(); }
        Result<std::size_t> ReadAt(std::uint64_t Offset, std::span<std::byte> Out) override;
        std::optional<std::uint64_t> Size() const override { return FileSize; }

    private:
        /** Guards File (seek + read must be atomic). */
        mutable std::mutex Mutex;
        std::ifstream File;
        std::uint64_t FileSize = 0;
    };
} // namespace unsignedhx
