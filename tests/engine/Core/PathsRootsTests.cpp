#include <gtest/gtest.h>

#include <filesystem>
#include <string>

#include "engine/Public/Core/FsNoThrow.h"
#include "engine/Public/Core/Paths.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;

// Paths::InitialiseRoots (ADR-0251): the Android layout, injected by the platform instead of
// resolved. No Windows calls of its own, so the suite can run on the emulator (14.1.9).

namespace {
    /** Three empty roots under the test home, as Android's filesDir / noBackupFilesDir / cacheDir. */
    struct InjectedRoots {
        std::filesystem::path Data;
        std::filesystem::path NoBackup;
        std::filesystem::path Cache;

        explicit InjectedRoots(const char* Name) {
            const std::filesystem::path Base = Testing::TestTempDir("ytm-paths-roots") / Name;
            std::error_code Ec;
            std::filesystem::remove_all(Base, Ec);
            Data = Base / "files";
            NoBackup = Base / "no_backup";
            Cache = Base / "cache";
        }

        /** Back to the desktop roots (the test home override) for whatever runs next in this process. */
        ~InjectedRoots() {
            Paths::ClearInjectedRoots();
            (void)Paths::Initialise();
        }
    };
} // namespace

TEST(PathsRoots, InjectedRootsMapToTheAndroidLayout) {
    const InjectedRoots Roots("layout");
    ASSERT_TRUE(Paths::InitialiseRoots(Roots.Data, Roots.NoBackup, Roots.Cache));
    EXPECT_TRUE(Paths::HasInjectedRoots());

    EXPECT_EQ(Paths::GetDataDir(), Roots.Data.lexically_normal());
    EXPECT_EQ(Paths::GetSettingsFile(), Roots.Data / "settings.json");
    EXPECT_EQ(Paths::GetLogsDir(), Roots.Data / "logs") << "files/logs";
    EXPECT_EQ(Paths::GetNoBackupDir(), Roots.NoBackup.lexically_normal()) << "secrets are never backed up";
    EXPECT_EQ(Paths::GetAudioCacheDir(), Roots.NoBackup / "cache" / "audio") << "downloads must survive a cacheDir purge";
    EXPECT_EQ(Paths::GetCacheDir(), Roots.Cache.lexically_normal()) << "regenerable caches go where the system may purge them";

    for (const std::filesystem::path& Dir : {Roots.Data, Roots.NoBackup, Roots.Cache, Paths::GetLogsDir(), Paths::GetSkinsDir(), Paths::GetThemesDir()}) {
        EXPECT_TRUE(std::filesystem::is_directory(Dir)) << FsNoThrow::ToUtf8(Dir);
    }
    EXPECT_TRUE(Paths::GetMigrationReport().empty()) << "no legacy migration with injected roots";
}

TEST(PathsRoots, InitialiseKeepsInjectedRootsUntilCleared) {
    const InjectedRoots Roots("keep");
    ASSERT_TRUE(Paths::InitialiseRoots(Roots.Data, Roots.NoBackup, Roots.Cache));
    ASSERT_TRUE(Paths::Initialise()) << "a later Initialise (Engine::Create calls it) must not look up known folders";
    EXPECT_EQ(Paths::GetDataDir(), Roots.Data.lexically_normal());

    Paths::ClearInjectedRoots();
    EXPECT_FALSE(Paths::HasInjectedRoots());
    ASSERT_TRUE(Paths::Initialise());
    EXPECT_NE(Paths::GetDataDir(), Roots.Data.lexically_normal()) << "desktop roots again";
    EXPECT_EQ(Paths::GetNoBackupDir(), Paths::GetDataDir()) << "on desktop secrets stay in the data root";
    EXPECT_EQ(Paths::GetAudioCacheDir(), Paths::GetCacheDir() / "audio");
}

TEST(PathsRoots, RejectsEmptyAndRelativeRoots) {
    const InjectedRoots Roots("reject");
    EXPECT_EQ(Paths::InitialiseRoots({}, Roots.NoBackup, Roots.Cache).error().Code, ErrorCode::InvalidArgument);
    EXPECT_EQ(Paths::InitialiseRoots(Roots.Data, "relative/no_backup", Roots.Cache).error().Code, ErrorCode::InvalidArgument);
    EXPECT_EQ(Paths::InitialiseRoots(Roots.Data, Roots.NoBackup, "cache").error().Code, ErrorCode::InvalidArgument);
    EXPECT_FALSE(Paths::HasInjectedRoots()) << "a rejected call changes nothing";
}

TEST(PathsRoots, Utf8FolderNamesRoundTrip) {
    // FolderName is UTF-8 in the header; FromUtf8/ToUtf8 must round-trip it and non-ASCII names.
    EXPECT_EQ(FsNoThrow::ToUtf8(FsNoThrow::FromUtf8(Paths::FolderName)), std::string(Paths::FolderName));
    const std::string Accented = "M\xC3\xBAsica \xE9\x9F\xB3\xE6\xA5\xBD"; // "Música 音楽"
    EXPECT_EQ(FsNoThrow::ToUtf8(FsNoThrow::FromUtf8(Accented)), Accented);
    const InjectedRoots Roots("utf8");
    const std::filesystem::path Data = Roots.Data / FsNoThrow::FromUtf8(Accented);
    ASSERT_TRUE(Paths::InitialiseRoots(Data, Roots.NoBackup, Roots.Cache));
    EXPECT_TRUE(std::filesystem::is_directory(Data));
}
