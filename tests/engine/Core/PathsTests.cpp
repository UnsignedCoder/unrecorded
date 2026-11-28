#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <span>
#include <vector>

#include <windows.h>

#include "engine/Public/Auth/CookieJar.h"
#include "engine/Public/Auth/CredentialStore.h"
#include "engine/Public/Cache/AudioCacheManager.h"
#include "engine/Public/Core/Paths.h"

using namespace unsignedhx;

// TestHomeGuard gives this process its own home under <build>/tests/test-home (ADR-0214), so this never touches the real profile.
TEST(Paths, InitialiseCreatesEveryFolderUnderOverride) {
    ASSERT_TRUE(Paths::Initialise());
    for (const auto& Dir : {Paths::GetDataDir(), Paths::GetLocalDir(), Paths::GetLogsDir(), Paths::GetCacheDir(),
                            Paths::GetSkinsDir(), Paths::GetThemesDir()}) {
        EXPECT_TRUE(std::filesystem::is_directory(Dir)) << Dir.string();
    }
    EXPECT_EQ(Paths::GetSettingsFile().filename(), "settings.json");
    EXPECT_EQ(Paths::GetSettingsFile().parent_path(), Paths::GetDataDir());
    EXPECT_NE(Paths::GetDataDir(), Paths::GetLocalDir()) << "durable vs regenerable data stay separate";
}

// ADR-0214: under ctest (YTM_TEST_HOME_ROOT set) every test process has a home of its own,
// <root>\p<pid>, so parallel test processes never share a queue, settings or a page cache.
TEST(Paths, EachTestProcessHasItsOwnHome) {
    wchar_t Root[MAX_PATH]{};
    wchar_t Home[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"YTM_TEST_HOME_ROOT", Root, MAX_PATH) == 0) {
        GTEST_SKIP() << "not run by ctest";
    }
    ASSERT_GT(GetEnvironmentVariableW(L"YTM_DESKTOP_HOME", Home, MAX_PATH), 0u);
    const std::filesystem::path Mine(Home);
    EXPECT_EQ(Mine.filename().wstring(), L"p" + std::to_wstring(GetCurrentProcessId()));
    EXPECT_EQ(std::filesystem::weakly_canonical(Mine.parent_path()), std::filesystem::weakly_canonical(std::filesystem::path(Root)));
    ASSERT_TRUE(Paths::Initialise());
    const std::wstring Data = std::filesystem::weakly_canonical(Paths::GetDataDir()).wstring();
    EXPECT_EQ(Data.rfind(std::filesystem::weakly_canonical(Mine).wstring(), 0), 0u) << "the data folder is inside this process's home";
}

// Regression (M0 security pass): a UNC override would put settings/logs/credentials on a
// remote host and leak the NTLM hash.
TEST(Paths, OverrideRejectsUncAndRelativePaths) {
    wchar_t* Saved = nullptr;
    size_t SavedLength = 0;
    _wdupenv_s(&Saved, &SavedLength, L"YTM_DESKTOP_HOME");

    for (const wchar_t* Bad : {L"\\\\attacker.example\\share\\ytm", L"//attacker.example/share", L"relative\\dir", L"\\\\?\\UNC\\host\\share"}) {
        _wputenv_s(L"YTM_DESKTOP_HOME", Bad);
        const Result<void> Init = Paths::Initialise();
        ASSERT_FALSE(Init) << "accepted override";
        EXPECT_EQ(Init.error().Code, ErrorCode::InvalidArgument);
    }

    _wputenv_s(L"YTM_DESKTOP_HOME", Saved ? Saved : L"");
    free(Saved);
    ASSERT_TRUE(Paths::Initialise()) << "restored override works again";
}

// --- Rename migration (9.11.4): ytm-desktop -> Unrecorded, in a scratch folder under the test home ---

namespace {
    /** A fresh, empty folder under the test home for one migration test. */
    std::filesystem::path MigrationScratch(const char* Name) {
        EXPECT_TRUE(Paths::Initialise());
        const auto Dir = Paths::GetLocalDir() / "migration-tests" / Name;
        std::error_code Ec;
        std::filesystem::remove_all(Dir, Ec);
        std::filesystem::create_directories(Dir);
        return Dir;
    }

    /** Writes Text to Path, creating parent folders. */
    void WriteText(const std::filesystem::path& Path, const std::string& Text) {
        std::filesystem::create_directories(Path.parent_path());
        std::ofstream(Path, std::ios::binary) << Text;
    }

    /** Reads a whole file. */
    std::string ReadText(const std::filesystem::path& Path) {
        std::ifstream File(Path, std::ios::binary);
        return {std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
    }
} // namespace

TEST(PathsMigration, NothingToDoWithoutALegacyFolder) {
    const auto Base = MigrationScratch("none");
    std::string Detail;
    EXPECT_EQ(Paths::MigrateLegacyFolder(Base / "ytm-desktop", Base / "Unrecorded", Detail), Paths::Migration::NothingToMigrate);
    EXPECT_TRUE(Detail.empty());
    EXPECT_FALSE(std::filesystem::exists(Base / "Unrecorded")) << "migration never creates the new folder itself";
}

TEST(PathsMigration, MovesTheWholeLegacyFolder) {
    const auto Base = MigrationScratch("move");
    WriteText(Base / "ytm-desktop" / "settings.json", R"({"a":1})");
    WriteText(Base / "ytm-desktop" / "skins" / "mine" / "skin.json", "{}");
    std::string Detail;
    ASSERT_EQ(Paths::MigrateLegacyFolder(Base / "ytm-desktop", Base / "Unrecorded", Detail), Paths::Migration::Moved) << Detail;
    EXPECT_FALSE(std::filesystem::exists(Base / "ytm-desktop"));
    EXPECT_EQ(ReadText(Base / "Unrecorded" / "settings.json"), R"({"a":1})");
    EXPECT_TRUE(std::filesystem::exists(Base / "Unrecorded" / "skins" / "mine" / "skin.json"));
    EXPECT_NE(Detail.find("Moved"), std::string::npos);

    // Idempotent: the next start finds nothing to move.
    EXPECT_EQ(Paths::MigrateLegacyFolder(Base / "ytm-desktop", Base / "Unrecorded", Detail), Paths::Migration::NothingToMigrate);
}

TEST(PathsMigration, ReplacesAnEmptyNewFolder) {
    const auto Base = MigrationScratch("empty-new");
    WriteText(Base / "ytm-desktop" / "queue.json", "[]");
    std::filesystem::create_directories(Base / "Unrecorded");
    std::string Detail;
    ASSERT_EQ(Paths::MigrateLegacyFolder(Base / "ytm-desktop", Base / "Unrecorded", Detail), Paths::Migration::Moved) << Detail;
    EXPECT_EQ(ReadText(Base / "Unrecorded" / "queue.json"), "[]");
}

TEST(PathsMigration, NeverMergesWhenBothHoldData) {
    const auto Base = MigrationScratch("both");
    WriteText(Base / "ytm-desktop" / "settings.json", "old");
    WriteText(Base / "Unrecorded" / "settings.json", "new");
    std::string Detail;
    EXPECT_EQ(Paths::MigrateLegacyFolder(Base / "ytm-desktop", Base / "Unrecorded", Detail), Paths::Migration::KeptCurrent);
    EXPECT_EQ(ReadText(Base / "Unrecorded" / "settings.json"), "new");
    EXPECT_EQ(ReadText(Base / "ytm-desktop" / "settings.json"), "old") << "the old folder is left untouched";
    EXPECT_NE(Detail.find("not merging"), std::string::npos) << Detail;
}

TEST(PathsMigration, FailedMoveKeepsEverythingInTheLegacyFolder) {
    const auto Base = MigrationScratch("locked");
    WriteText(Base / "ytm-desktop" / "listening.db", "rows");
    // An exclusive handle (no FILE_SHARE_DELETE), like a still-running old build holding a file.
    const HANDLE Held = CreateFileW((Base / "ytm-desktop" / "listening.db").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(Held, INVALID_HANDLE_VALUE);
    std::string Detail;
    const Paths::Migration Outcome = Paths::MigrateLegacyFolder(Base / "ytm-desktop", Base / "Unrecorded", Detail);
    CloseHandle(Held);
    EXPECT_EQ(Outcome, Paths::Migration::UsingLegacy) << Detail;
    EXPECT_EQ(ReadText(Base / "ytm-desktop" / "listening.db"), "rows");
    EXPECT_FALSE(std::filesystem::exists(Base / "Unrecorded")) << "nothing half-moved";
}

TEST(PathsMigration, RefusesAJunctionAtTheOldName) {
    const auto Base = MigrationScratch("junction");
    const auto Elsewhere = Base / "elsewhere";
    WriteText(Elsewhere / "planted.txt", "x");
    // A directory symlink needs a privilege; a junction doesn't, so that is what a planter would use.
    const std::wstring Command = L"cmd /c mklink /J \"" + (Base / "ytm-desktop").wstring() + L"\" \"" + Elsewhere.wstring() + L"\" >nul";
    ASSERT_EQ(_wsystem(Command.c_str()), 0);
    std::string Detail;
    EXPECT_EQ(Paths::MigrateLegacyFolder(Base / "ytm-desktop", Base / "Unrecorded", Detail), Paths::Migration::SkippedReparsePoint);
    EXPECT_FALSE(std::filesystem::exists(Base / "Unrecorded"));
    EXPECT_TRUE(std::filesystem::exists(Elsewhere / "planted.txt"));
    RemoveDirectoryW((Base / "ytm-desktop").c_str()); // removes the junction, not its target
}

// DPAPI binds to the user, not the path: the session and the cache key still open after the move.
TEST(PathsMigration, DpapiFilesStillOpenAfterTheMove) {
    const auto Base = MigrationScratch("dpapi");
    const auto Old = Base / "ytm-desktop";
    const auto New = Base / "Unrecorded";
    std::filesystem::create_directories(Old);
    {
        CookieJar Jar;
        Jar.Set("SAPISID", "migrated-session-value");
        ASSERT_TRUE(CredentialStore(Old / "cookies.bin").Save(Jar));
        auto Cache = AudioCacheManager::Create(Old / "cache" / "audio", Old / "audio_cache_key.bin", 10'000'000);
        ASSERT_TRUE(Cache) << Cache.error().ToString();
        const std::vector<std::uint8_t> Bytes(4096, 0x5A);
        ASSERT_TRUE((*Cache)->Store("migrateAAAA", std::span(Bytes), 140));
    }
    std::string Detail;
    ASSERT_EQ(Paths::MigrateLegacyFolder(Old, New, Detail), Paths::Migration::Moved) << Detail;

    const Result<CookieJar> Loaded = CredentialStore(New / "cookies.bin").Load();
    ASSERT_TRUE(Loaded) << Loaded.error().ToString();
    EXPECT_EQ(Loaded->Get("SAPISID"), "migrated-session-value");

    auto Cache = AudioCacheManager::Create(New / "cache" / "audio", New / "audio_cache_key.bin", 10'000'000);
    ASSERT_TRUE(Cache) << Cache.error().ToString();
    EXPECT_TRUE((*Cache)->IsCached("migrateAAAA")) << "same key: the inventory decrypts and the name still maps";
    auto Source = (*Cache)->Open("migrateAAAA");
    EXPECT_TRUE(Source) << (Source ? std::string() : Source.error().ToString());
}
