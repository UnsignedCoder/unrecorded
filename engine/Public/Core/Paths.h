#pragma once
#include <filesystem>
#include <string>
#include <vector>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief Resolves and creates the per-user folders the engine reads and writes.
     *
     * Small, durable data (settings, credentials, library metadata, skins, themes)
     * goes in the roaming profile under `%APPDATA%\Unrecorded`. Bulky, regenerable
     * data (audio and thumbnail caches, logs) goes in `%LOCALAPPDATA%\Unrecorded`, so
     * it never syncs across machines and roaming profiles stay small.
     *
     * Builds before the rename used `ytm-desktop` for both folders. Initialise() moves such a
     * folder to the new name once (MigrateLegacyFolder, ADR-0062) and keeps the outcome for
     * main() to log once the log file is open (GetMigrationReport).
     *
     * @note Setting the environment variable YTM_DESKTOP_HOME redirects both roots to
     *       `<YTM_DESKTOP_HOME>/roaming` and `<YTM_DESKTOP_HOME>/local`. Tests and the
     *       CLI use this to stay out of the real profile. No migration runs then.
     * @see Settings, Logger::EnableFileOutput
     */
    class Paths {
    public:
        /** @brief What MigrateLegacyFolder did with one legacy folder. */
        enum class Migration {
            /** No legacy folder: nothing to do (fresh install, or already migrated). */
            NothingToMigrate,
            /** The legacy folder was renamed to the new name in one step. */
            Moved,
            /** Both folders hold data: nothing was merged, the new one is used, the old one stays. */
            KeptCurrent,
            /** The legacy folder is a junction or symlink: not followed, not moved; the new one is used. */
            SkippedReparsePoint,
            /** The rename failed (files in use, another volume): the legacy folder is used this run. */
            UsingLegacy,
        };

        /**
         * @brief Resolves the roots, migrates legacy folders and creates every folder.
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

        // --- Rename migration (9.11.4) ---

        /**
         * @brief Moves `Legacy` to `Current` when only the legacy folder holds data.
         *
         * The move is one rename (`MoveFileExW` without copy: atomic on one volume), so either
         * everything is at the new path or nothing moved. Nothing is ever copied or merged. An
         * existing but empty `Current` (left by an earlier failed start) is removed first. DPAPI
         * blobs (cookies.bin, audio_cache_key.bin) stay valid: DPAPI binds to the user, not the path.
         * @param Legacy The old folder (`...\ytm-desktop`).
         * @param Current The new folder (`...\Unrecorded`). Its parent must exist.
         * @param OutDetail Set to a one-line description for the log (paths and any OS error).
         * @return The outcome. The folder to use is `Legacy` only for Migration::UsingLegacy.
         */
        static Migration MigrateLegacyFolder(const std::filesystem::path& Legacy, const std::filesystem::path& Current, std::string& OutDetail);

        /** @brief Lines describing what the last Initialise() migrated (empty if nothing happened). main() logs them. */
        static const std::vector<std::string>& GetMigrationReport();

        /** @brief The folder name under `%APPDATA%` and `%LOCALAPPDATA%`. */
        static constexpr const wchar_t* FolderName = L"Unrecorded";
        /** @brief The folder name used before the rename. */
        static constexpr const wchar_t* LegacyFolderName = L"ytm-desktop";

    private:
        /** Roaming root, resolved by Initialise(). */
        static std::filesystem::path DataDir;
        /** Local root, resolved by Initialise(). */
        static std::filesystem::path LocalDir;
        /** What the last Initialise() migrated, for main() to log. */
        static std::vector<std::string> MigrationReport;
    };
} // namespace unsignedhx
