#include <gtest/gtest.h>

#include <string>

#include "engine/Public/Core/Version.h"

using namespace unsignedhx;

// One version source (9.10.5): project(VERSION) feeds every string; dev builds carry the SHA.
TEST(Version, BuildVersionComesFromTheProjectVersion) {
    const std::string Plain = EngineVersion;
    EXPECT_EQ(Plain, std::to_string(VersionMajor) + "." + std::to_string(VersionMinor) + "." + std::to_string(VersionPatch));
    const std::string Build = BuildVersion;
    ASSERT_TRUE(Build.starts_with(Plain)) << Build;
    const std::string Revision = GitRevision;
    EXPECT_FALSE(Revision.empty());
    if (Build != Plain) {
        EXPECT_EQ(Build, Plain + "-dev+" + Revision) << "dev builds: <version>-dev+<short sha>";
    }
    EXPECT_STREQ(ProductName, "Unrecorded");
}
