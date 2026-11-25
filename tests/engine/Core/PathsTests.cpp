#include <gtest/gtest.h>

#include <filesystem>

#include "engine/Public/Core/Paths.h"

using namespace unsignedhx;

// ctest sets YTM_DESKTOP_HOME to <build>/tests/test-home, so this never touches the real profile.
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
