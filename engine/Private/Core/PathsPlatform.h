#pragma once
#include <filesystem>

#include "engine/Public/Core/Result.h"

namespace unsignedhx::PathsPlatform {
    // The platform half of Paths (ADR-0251): Private/Platform/Win/Paths.cpp and
    // Private/Platform/Posix/Paths.cpp. Everything else (roots, migration, folder creation) is in
    // the portable Private/Core/Paths.cpp.

    /** @brief The base folders the per-user roots live in (before the `Unrecorded` folder name). */
    struct DefaultBases {
        /** Roaming, durable data (`%APPDATA%`). */
        std::filesystem::path Roaming;
        /** Local, regenerable data (`%LOCALAPPDATA%`). */
        std::filesystem::path Local;
    };

    /** @brief The YTM_DESKTOP_HOME override, or empty when it isn't set. */
    std::filesystem::path ReadHomeOverride();

    /**
     * @brief Checks that a YTM_DESKTOP_HOME value is a local absolute path.
     * @param Override The value from ReadHomeOverride.
     * @return InvalidArgument with the reason when it isn't.
     */
    Result<void> ValidateHomeOverride(const std::filesystem::path& Override);

    /**
     * @brief The platform's per-user base folders.
     * @return The folders; an error where the platform has none to look up (Android: roots are
     *         injected through Paths::InitialiseRoots).
     */
    Result<DefaultBases> ResolveDefaultBases();
} // namespace unsignedhx::PathsPlatform
