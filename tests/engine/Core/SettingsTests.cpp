#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "engine/Public/Core/Settings.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;

namespace {
    std::filesystem::path FreshFile(const char* Name) {
        const auto Dir = Testing::TestTempDir("ytm-settings-tests");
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

TEST(Settings, TypeConfusedFilesAreQuarantinedNotFatal) {
    // Each of these threw nlohmann::type_error out of Load()/Migrate() or the theme/skin readers.
    const char* Hostile[] = {
        R"({"schema_version":"1"})",
        R"({"schema_version":1.5})",
        R"({"schema_version":[1]})",
        R"({"schema_version":1,"ui":"dark"})",
        R"({"schema_version":1,"ui":{"theme":42}})",
        R"({"schema_version":1,"ui":{"skin":{"id":"x"}}})",
        R"({"schema_version":1,"ui":{"skins":"all"}})",
        R"({"schema_version":1,"ui":{"skins":{"trusted":"skin-a"}}})",
        R"({"schema_version":1,"ui":{"skins":{"trusted":["ok",7]}}})",
        R"({"schema_version":1,"playback":"loud"})",
        R"({"schema_version":1,"playback":{"crossfade_seconds":"5"}})",
        R"({"schema_version":1,"playback":{"exclusive":1}})",
        R"({"schema_version":1,"jam":{"server_url":["wss://x"]}})",
        R"({"schema_version":1,"logs":{"levels":{"LogNet":3}}})",
        R"({"schema_version":1,"logs":"verbose"})",
    };
    int Index = 0;
    for (const char* Text : Hostile) {
        const auto Path = FreshFile(("hostile" + std::to_string(Index++) + ".json").c_str());
        { std::ofstream(Path) << Text; }
        Settings S;
        ASSERT_TRUE(S.Load(Path)) << Text;
        EXPECT_TRUE(std::filesystem::exists(std::filesystem::path(Path) += ".corrupt")) << Text;
        EXPECT_FALSE(std::filesystem::exists(Path)) << Text;
        EXPECT_EQ(S.Get<int>("schema_version", 0), Settings::CurrentSchemaVersion) << Text;
        EXPECT_EQ(S.Get<std::string>("ui.theme", "default"), "default") << "defaults, not the bad values: " << Text;
        EXPECT_TRUE(S.Get<std::vector<std::string>>("ui.skins.trusted", {}).empty()) << Text;
    }

    // Well-typed files with unknown extra keys still load untouched.
    const auto Good = FreshFile("good.json");
    { std::ofstream(Good) << R"({"schema_version":1,"ui":{"theme":"nord","skins":{"trusted":["a","b"]}},"future":{"x":[1]}})"; }
    Settings S;
    ASSERT_TRUE(S.Load(Good));
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path(Good) += ".corrupt"));
    EXPECT_EQ(S.Get<std::string>("ui.theme", ""), "nord");
    EXPECT_EQ(S.Get<std::vector<std::string>>("ui.skins.trusted", {}).size(), 2u);
}

TEST(Settings, SaveBeforeLoadIsAnError) {
    Settings S;
    const auto SaveResult = S.Save();
    ASSERT_FALSE(SaveResult);
    EXPECT_EQ(SaveResult.error().Code, ErrorCode::InvalidState);
}
