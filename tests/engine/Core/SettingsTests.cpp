#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include "engine/Public/Core/Settings.h"

using namespace unsignedhx;

namespace {
    std::filesystem::path FreshFile(const char* Name) {
        const auto Dir = std::filesystem::temp_directory_path() / "ytm-settings-tests";
        std::filesystem::create_directories(Dir);
        const auto Path = Dir / Name;
        std::filesystem::remove(Path);
        std::filesystem::remove(std::filesystem::path(Path) += ".corrupt");
        return Path;
    }
} // namespace

TEST(Settings, MissingFileYieldsDefaults) {
    Settings S;
    ASSERT_TRUE(S.Load(FreshFile("missing.json")));
    EXPECT_EQ(S.Get<int>("playback.crossfade_seconds", 6), 6);
    EXPECT_EQ(S.Get<int>("schema_version", 0), Settings::CurrentSchemaVersion);
}

TEST(Settings, DottedSetGetAndRoundTrip) {
    const auto Path = FreshFile("roundtrip.json");
    {
        Settings S;
        ASSERT_TRUE(S.Load(Path));
        S.Set("playback.quality", std::string("high"));
        S.Set("cache.max_bytes", 2147483648ll);
        S.Set("ui.theme", std::string("nord"));
        ASSERT_TRUE(S.Save());
    }
    Settings Reloaded;
    ASSERT_TRUE(Reloaded.Load(Path));
    EXPECT_EQ(Reloaded.Get<std::string>("playback.quality", ""), "high");
    EXPECT_EQ(Reloaded.Get<long long>("cache.max_bytes", 0), 2147483648ll);
    EXPECT_EQ(Reloaded.Get<std::string>("ui.theme", ""), "nord");
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path(Path) += ".tmp")) << "temp file cleaned up";
}

TEST(Settings, WrongTypeFallsBackToDefault) {
    Settings S;
    ASSERT_TRUE(S.Load(FreshFile("types.json")));
    S.Set("playback.quality", std::string("high"));
    EXPECT_EQ(S.Get<int>("playback.quality", 7), 7);
    EXPECT_EQ(S.Get<int>("playback.quality.deeper", 3), 3);
}

TEST(Settings, CorruptFileIsQuarantined) {
    const auto Path = FreshFile("corrupt.json");
    {
        std::ofstream File(Path);
        File << "{ this is not json";
    }
    Settings S;
    ASSERT_TRUE(S.Load(Path));
    EXPECT_TRUE(std::filesystem::exists(std::filesystem::path(Path) += ".corrupt"));
    EXPECT_EQ(S.Get<int>("schema_version", 0), Settings::CurrentSchemaVersion);
}

TEST(Settings, UnversionedFileIsMigrated) {
    const auto Path = FreshFile("v0.json");
    {
        std::ofstream File(Path);
        File << R"({"ui":{"theme":"amoled"}})";
    }
    Settings S;
    ASSERT_TRUE(S.Load(Path));
    EXPECT_EQ(S.Get<int>("schema_version", 0), 1);
    EXPECT_EQ(S.Get<std::string>("ui.theme", ""), "amoled");
}

TEST(Settings, SaveBeforeLoadIsAnError) {
    Settings S;
    const auto SaveResult = S.Save();
    ASSERT_FALSE(SaveResult);
    EXPECT_EQ(SaveResult.error().Code, ErrorCode::InvalidState);
}
