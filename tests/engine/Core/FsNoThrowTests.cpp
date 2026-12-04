#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include <windows.h>

#include "engine/Public/Core/FsNoThrow.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;

namespace {
    /** "日本語" (Japanese): not representable in a Western ANSI code page such as 1252. */
    const std::filesystem::path NonAnsiName = std::filesystem::path(L"日本語.txt");

    std::filesystem::path FreshDir(const std::string& Name) {
        const std::filesystem::path Dir = Testing::TestTempDir(Name);
        std::error_code Ec;
        std::filesystem::remove_all(Dir, Ec);
        std::filesystem::create_directories(Dir);
        return Dir;
    }

    void Touch(const std::filesystem::path& File) { std::ofstream(File, std::ios::binary) << "x"; }
} // namespace

TEST(FsNoThrow, PathStringThrowsOnNonAnsiNamesWhichIsWhyThisExists) {
    if (GetACP() == CP_UTF8) {
        GTEST_SKIP() << "the system code page is UTF-8, so path::string() can represent everything";
    }
    EXPECT_THROW((void)NonAnsiName.string(), std::system_error);
    EXPECT_NO_THROW((void)FsNoThrow::ToUtf8(NonAnsiName));
}

TEST(FsNoThrow, ToUtf8GivesTheUtf8Bytes) {
    EXPECT_EQ(FsNoThrow::ToUtf8(NonAnsiName), "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E.txt");
    EXPECT_EQ(FsNoThrow::ToUtf8(std::filesystem::path("plain/ascii.log")), "plain/ascii.log");
    EXPECT_EQ(FsNoThrow::ToUtf8(std::filesystem::path()), "");
}

TEST(FsNoThrow, ForEachEntryVisitsEveryEntryIncludingNonAnsiNames) {
    const std::filesystem::path Dir = FreshDir("fsnothrow-list");
    Touch(Dir / "a.img");
    Touch(Dir / NonAnsiName);
    std::filesystem::create_directories(Dir / "sub");
    std::vector<std::string> Seen;
    const std::error_code Ec = FsNoThrow::ForEachEntry(Dir, [&](const std::filesystem::directory_entry& Entry) {
        Seen.push_back(FsNoThrow::ToUtf8(Entry.path().filename()));
    });
    EXPECT_FALSE(Ec) << Ec.message();
    std::ranges::sort(Seen);
    EXPECT_EQ(Seen, (std::vector<std::string>{"a.img", "sub", FsNoThrow::ToUtf8(NonAnsiName)}));
}

TEST(FsNoThrow, ForEachEntryStopsWhenTheVisitorReturnsFalse) {
    const std::filesystem::path Dir = FreshDir("fsnothrow-stop");
    for (int I = 0; I < 5; ++I) {
        Touch(Dir / ("f" + std::to_string(I)));
    }
    int Visited = 0;
    const std::error_code Ec = FsNoThrow::ForEachEntry(Dir, [&](const std::filesystem::directory_entry&) { return ++Visited < 2; });
    EXPECT_FALSE(Ec);
    EXPECT_EQ(Visited, 2);
}

TEST(FsNoThrow, ForEachEntryOnAMissingFolderReportsTheErrorAndVisitsNothing) {
    int Visited = 0;
    std::error_code Ec;
    EXPECT_NO_THROW(Ec = FsNoThrow::ForEachEntry(FreshDir("fsnothrow-missing") / "nope", [&](const std::filesystem::directory_entry&) { ++Visited; }));
    EXPECT_TRUE(Ec);
    EXPECT_EQ(Visited, 0);
}

TEST(FsNoThrow, ForEachEntrySurvivesEntriesDeletedMidWalk) {
    // Deleting while walking is the everyday version of "reading the next entry fails"; whatever
    // the OS returns, the walk must end without an exception.
    const std::filesystem::path Dir = FreshDir("fsnothrow-delete");
    for (int I = 0; I < 50; ++I) {
        Touch(Dir / ("f" + std::to_string(I)));
    }
    EXPECT_NO_THROW(FsNoThrow::ForEachEntry(Dir, [&](const std::filesystem::directory_entry&) {
        std::error_code Ignored;
        std::filesystem::remove_all(Dir, Ignored);
    }));
}
