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
