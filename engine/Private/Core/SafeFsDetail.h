#pragma once
#include <filesystem>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Core/SafeFs.h"

namespace unsignedhx::SafeFsDetail {
    // Shared by Private/Core/SafeFs.cpp (portable) and the platform implementations in
    // Private/Platform/Win/SafeFs.cpp and Private/Platform/Posix/SafeFs.cpp (ADR-0251).

    /**
     * @brief Absolute, lexically normal form without a trailing separator.
     * @param Path Any path.
     */
    std::filesystem::path Normalise(const std::filesystem::path& Path);

    /**
     * @brief True if A and B name the same entry the way the filesystem compares names.
     *
     * Platform: case-insensitive ordinal (`CompareStringOrdinal`) on Windows, byte for byte on POSIX.
     * @param A Normalised path.
     * @param B Normalised path.
     */
    bool SameName(const std::filesystem::path& A, const std::filesystem::path& B);

    /**
     * @brief True if Root is Path or one of its ancestors (component-wise, through SameName).
     * @param Path Normalised path.
     * @param Root Normalised root.
     */
    bool IsUnder(const std::filesystem::path& Path, const std::filesystem::path& Root);

    /**
     * @brief The longest registered trusted root containing Normal, or empty.
     * @param Normal Normalised path.
     */
    std::filesystem::path FindRoot(const std::filesystem::path& Normal);

    /**
     * @brief True if Normal lies strictly inside a registered root.
     * @param Normal Normalised path.
     */
    bool IsBelowRoot(const std::filesystem::path& Normal);

    /**
     * @brief Refuses a link among the components strictly between Normal and its root, plus Normal
     *        itself when bIncludeLeaf. Without a root covering Normal only the leaf can count.
     * @param Normal Normalised path.
     * @param bIncludeLeaf Check Normal itself too.
     */
    Result<void> CheckChain(const std::filesystem::path& Normal, bool bIncludeLeaf);

    /**
     * @brief Closes a native handle (platform: `CloseHandle` or `close`).
     * @param Handle A valid native value.
     */
    void CloseNative(UniqueFileHandle::NativeType Handle) noexcept;
} // namespace unsignedhx::SafeFsDetail
