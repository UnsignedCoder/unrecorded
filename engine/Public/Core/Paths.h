#pragma once
#include <filesystem>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief Resolves and creates the per-user folders the engine reads and writes.
     *
     * Small, durable data (settings, credentials, library metadata, skins, themes)
     * goes in the roaming profile under `%APPDATA%\ytm-desktop`. Bulky, regenerable
     * data (audio and thumbnail caches, logs) goes in `%LOCALAPPDATA%\ytm-desktop`, so
     * it never syncs across machines and roaming profiles stay small.
     *
     * @note Setting the environment variable YTM_DESKTOP_HOME redirects both roots to
     *       `<YTM_DESKTOP_HOME>/roaming` and `<YTM_DESKTOP_HOME>/local`. Tests and the
     *       CLI use this to stay out of the real profile.
     * @see Settings, Logger::EnableFileOutput
     */
    class Paths {
    public:
        /**
         * @brief Resolves the roots and creates every folder.
         *
         * Call once at startup, before anything else touches the disk.
         * @return The error if a folder couldn't be created.
         */
        static Result<void> Initialise();

        /** @brief Roaming root: settings, credentials, metadata, skins, themes. */
        static const std::filesystem::path& GetDataDir();
        /** @brief Local root for regenerable data. */
        static const std::filesystem::path& GetLocalDir();
        /** @brief `<Local>/logs` */
        static std::filesystem::path GetLogsDir();
        /** @brief `<Local>/cache` (holds audio/, thumbnails/, lyrics/, player/) */
        static std::filesystem::path GetCacheDir();
        /** @brief `<Data>/skins` (user QML skins) */
        static std::filesystem::path GetSkinsDir();
        /** @brief `<Data>/themes` (user .ytmtheme files) */
        static std::filesystem::path GetThemesDir();
        /** @brief `<Data>/settings.json` */
        static std::filesystem::path GetSettingsFile();

    private:
        /** Roaming root, resolved by Initialise(). */
        static std::filesystem::path DataDir;
        /** Local root, resolved by Initialise(). */
        static std::filesystem::path LocalDir;
    };
} // namespace unsignedhx
