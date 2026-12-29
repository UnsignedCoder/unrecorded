#pragma once
#include <filesystem>
#include <string>
#include <string_view>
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
     * folder to the new name once (MigrateLegacyFolder, ADR-0082) and keeps the outcome for
     * main() to log once the log file is open (GetMigrationReport).
     *
     * On Android there are no known folders and no environment to read: the JNI layer calls
     * InitialiseRoots with the app's `filesDir`, `noBackupFilesDir` and `cacheDir` before
     * `Engine::Create`, and Initialise then keeps those roots (ADR-0251, PLATFORM_ANDROID.md).
     *
     * Implementations: `Private/Core/Paths.cpp` (portable: roots, migration, folder creation),
     * `Private/Platform/Win/Paths.cpp` (known folders, the environment, drive checks) and
     * `Private/Platform/Posix/Paths.cpp`.
     *
     * @note Setting the environment variable YTM_DESKTOP_HOME redirects both roots to
     *       `<YTM_DESKTOP_HOME>/roaming` and `<YTM_DESKTOP_HOME>/local`. Tests and the
     *       CLI use this to stay out of the real profile. No migration runs then.
     * @note Not thread-safe: call Initialise or InitialiseRoots once at startup, before any
     *       other thread reads a folder.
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

        /**
         * @brief Uses folders the platform hands us instead of resolving them (Android).
         *
         * Called from JNI with `Context.getFilesDir()`, `getNoBackupFilesDir()` and `getCacheDir()`
         * before `Engine::Create`. The data root also holds the logs (`<Data>/logs`); the cache
         * root holds the regenerable caches. No legacy migration runs. Later Initialise() calls
         * keep these roots until ClearInjectedRoots.
         * @param Data Durable app data (`filesDir`).
         * @param NoBackup Secrets and the audio cache, never backed up (`noBackupFilesDir`).
         * @param Cache Regenerable caches the system may purge (`cacheDir`).
         * @return InvalidArgument for an empty or relative root, or the error if a folder couldn't be created.
         */
        static Result<void> InitialiseRoots(const std::filesystem::path& Data, const std::filesystem::path& NoBackup, const std::filesystem::path& Cache);

        /** @brief True once InitialiseRoots succeeded (and until ClearInjectedRoots). */
        static bool HasInjectedRoots();

        /** @brief Forgets roots from InitialiseRoots so Initialise resolves them again (tests). */
        static void ClearInjectedRoots();

        /** @brief Roaming root: settings, credentials, metadata, skins, themes. */
        static const std::filesystem::path& GetDataDir();
        /** @brief Local root for regenerable data. */
        static const std::filesystem::path& GetLocalDir();
        /** @brief `<Local>/logs` */
        static std::filesystem::path GetLogsDir();
        /** @brief `<Local>/cache` (holds audio/, thumbnails/, lyrics/, player/); the injected cache root on Android. */
        static std::filesystem::path GetCacheDir();
        /**
         * @brief Where secrets and other never-backed-up data go: the injected `noBackupFilesDir` on
         *        Android, the roaming data root on desktop (Windows has no such distinction).
         */
        static const std::filesystem::path& GetNoBackupDir();
        /**
         * @brief The encrypted audio cache and offline downloads: `<Cache>/audio` on desktop,
         *        `<NoBackup>/cache/audio` on Android, where the system may purge `cacheDir` and
         *        downloads must survive (PLATFORM_ANDROID.md, storage).
         */
        static std::filesystem::path GetAudioCacheDir();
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
         * The move is one rename (SafeFs::Rename, never a copy: atomic on one volume), so either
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

        /** @brief The folder name under `%APPDATA%` and `%LOCALAPPDATA%` (UTF-8). */
        static constexpr std::string_view FolderName = "Unrecorded";
        /** @brief The folder name used before the rename (UTF-8). */
        static constexpr std::string_view LegacyFolderName = "ytm-desktop";

    private:
        /** Roaming root, resolved by Initialise(). */
        static std::filesystem::path DataDir;
        /** Local root, resolved by Initialise(). */
        static std::filesystem::path LocalDir;
        /** Never-backed-up root (NoBackup on Android, DataDir on desktop). */
        static std::filesystem::path NoBackupDir;
        /** Cache root (`<Local>/cache`, or the injected cache folder). */
        static std::filesystem::path CacheDir;
        /** True while the roots came from InitialiseRoots. */
        static bool bRootsInjected;
        /** What the last Initialise() migrated, for main() to log. */
        static std::vector<std::string> MigrationReport;
    };
} // namespace unsignedhx
