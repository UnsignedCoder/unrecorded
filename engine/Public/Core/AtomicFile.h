#pragma once
#include <cstdint>
#include <filesystem>
#include <span>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief Crash-safe file replacement: write a sibling `<target>.tmp`, flush it to disk, then
     *        rename it over the target through the still-open handle and flush again.
     *
     * Link-safe (M0-10, SafeFs): the temp file is created fresh with `CREATE_NEW` +
     * `FILE_FLAG_OPEN_REPARSE_POINT` after unlinking anything at its name, its final path is
     * verified, the rename goes through the exclusive handle (`FileRenameInfo`, the
     * `MOVEFILE_REPLACE_EXISTING` equivalent) while the destination folder is pinned, and a target
     * or folder that is a junction or symlink is refused.
     *
     * A crash or power loss leaves either the old file or the new one, never a torn mix. A
     * leftover `.tmp` from a crash is harmless; owners sweep them at startup (AudioCacheManager,
     * ThumbnailCache).
     *
     * @note Not thread-safe per target: callers serialise writers of the same path (the
     *       temp name is fixed, so two concurrent writers would share it).
     * @see docs/engine/CACHE_AND_ENCRYPTION.md
     */
    class AtomicFileWriter {
    public:
        /**
         * @brief Creates (truncating) the temp file next to Target.
         * @param Target Final path; its parent directory must exist.
         */
        static Result<AtomicFileWriter> Begin(const std::filesystem::path& Target);

        /** @brief Movable only: the writer owns the temp file handle. */
        AtomicFileWriter(AtomicFileWriter&& Other) noexcept;
        /** @brief Movable only. */
        AtomicFileWriter& operator=(AtomicFileWriter&& Other) noexcept;
        AtomicFileWriter(const AtomicFileWriter&) = delete;
        AtomicFileWriter& operator=(const AtomicFileWriter&) = delete;
        /** @brief Discards the temp file unless Commit() succeeded. */
        ~AtomicFileWriter();

        /**
         * @brief Appends bytes to the temp file.
         * @param Bytes Data to write.
         */
        Result<void> Append(std::span<const std::uint8_t> Bytes);

        /** @brief Flushes the temp file to disk and atomically replaces Target with it. */
        Result<void> Commit();

    private:
        AtomicFileWriter() = default;
        /** Closes the handle and deletes the temp file (no-op once committed). */
        void Discard() noexcept;

        /** Final destination. */
        std::filesystem::path Target;
        /** `<Target>.tmp`, written first. */
        std::filesystem::path Temp;
        /** Win32 HANDLE of the temp file (void* keeps windows.h out of this header). */
        void* Handle = nullptr;
        /** True once the rename succeeded (the temp file no longer exists). */
        bool bCommitted = false;
    };

    /**
     * @brief One-shot AtomicFileWriter: replaces Target with Bytes, durably.
     * @param Target Final path.
     * @param Bytes Complete new contents.
     */
    Result<void> WriteFileAtomic(const std::filesystem::path& Target, std::span<const std::uint8_t> Bytes);
} // namespace unsignedhx
