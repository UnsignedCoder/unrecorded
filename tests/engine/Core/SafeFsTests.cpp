#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <span>
#include <string>

#include <windows.h>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Logger.h"
#include "engine/Public/Core/SafeFs.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;

// M0-10: every rename/replace refuses links. Junctions need no privilege, so they are what a
// planter would use; file symlinks need Developer Mode and are skipped without it. Everything
// lives in the test process's own scratch folder (Testing::TestTempDir); junctions are removed with RemoveDirectoryW (removes the link, not its target).

namespace {
    /** A fresh scratch folder of this test process (Testing::TestTempDir), never the profile. */
    std::filesystem::path Scratch(const char* Name) {
        const auto Dir = Testing::TestTempDir("ytm-safefs-tests") / Name;
        std::error_code Ec;
        (void)SafeFs::RemoveTree(Dir);
        std::filesystem::create_directories(Dir, Ec);
        return Dir;
    }

    /** Writes Text to Path. */
    void WriteText(const std::filesystem::path& Path, const std::string& Text) {
        std::filesystem::create_directories(Path.parent_path());
        std::ofstream(Path, std::ios::binary) << Text;
    }

    /** Reads a whole file. */
    std::string ReadText(const std::filesystem::path& Path) {
        std::ifstream File(Path, std::ios::binary);
        return {std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
    }

    /** Creates a directory junction Link -> Target with mklink (no privilege needed). */
    bool MakeJunction(const std::filesystem::path& Link, const std::filesystem::path& Target) {
        const std::wstring Command = L"cmd /c mklink /J \"" + Link.wstring() + L"\" \"" + Target.wstring() + L"\" >nul";
        return _wsystem(Command.c_str()) == 0;
    }

    /** Writes Text through the atomic writer. */
    Result<void> AtomicWrite(const std::filesystem::path& Target, const std::string& Text) {
        return WriteFileAtomic(Target, std::span(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
    }
} // namespace

TEST(SafeFs, AtomicWriteUnlinksAPlantedHardLinkedTemp) {
    const auto Dir = Scratch("hardlink-temp");
    WriteText(Dir / "victim.txt", "keep");
    ASSERT_TRUE(CreateHardLinkW((Dir / "settings.json.tmp").c_str(), (Dir / "victim.txt").c_str(), nullptr));
    ASSERT_TRUE(AtomicWrite(Dir / "settings.json", "new"));
    EXPECT_EQ(ReadText(Dir / "settings.json"), "new");
    EXPECT_EQ(ReadText(Dir / "victim.txt"), "keep") << "the old writer truncated through the hard link";
}

TEST(SafeFs, AtomicWriteUnlinksAPlantedSymlinkedTemp) {
    const auto Dir = Scratch("symlink-temp");
    WriteText(Dir / "victim.txt", "keep");
    if (!CreateSymbolicLinkW((Dir / "cookies.bin.tmp").c_str(), (Dir / "victim.txt").c_str(), SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        GTEST_SKIP() << "file symlinks need Developer Mode or the privilege";
    }
    ASSERT_TRUE(AtomicWrite(Dir / "cookies.bin", "new"));
    EXPECT_EQ(ReadText(Dir / "victim.txt"), "keep");
    EXPECT_FALSE(SafeFs::IsReparsePoint(Dir / "cookies.bin"));
}

TEST(SafeFs, AtomicWriteRefusesAJunctionedFolderBelowARoot) {
    const auto Root = Scratch("root-junction");
    SafeFs::AddTrustedRoot(Root);
    const auto Elsewhere = Scratch("root-junction-elsewhere");
    ASSERT_TRUE(MakeJunction(Root / "cache", Elsewhere));
    const Result<void> Written = AtomicWrite(Root / "cache" / "inventory.bin", "x");
    EXPECT_FALSE(Written);
    EXPECT_FALSE(std::filesystem::exists(Elsewhere / "inventory.bin"));
    EXPECT_FALSE(std::filesystem::exists(Elsewhere / "inventory.bin.tmp"));
    EXPECT_FALSE(SafeFs::RefuseLinks(Root / "cache" / "deeper" / "file"));
    RemoveDirectoryW((Root / "cache").c_str());
}

TEST(SafeFs, ATrustedRootMayItselfBeAJunction) {
    // A user who moved AppData with a junction must keep working: the root and above are theirs.
    const auto Real = Scratch("real-root");
    const auto Parent = Scratch("linked-root-parent");
    ASSERT_TRUE(MakeJunction(Parent / "Unrecorded", Real));
    SafeFs::AddTrustedRoot(Parent / "Unrecorded");
    ASSERT_TRUE(AtomicWrite(Parent / "Unrecorded" / "settings.json", "ok"));
    EXPECT_EQ(ReadText(Real / "settings.json"), "ok");
    std::filesystem::create_directories(Real / "sub");
    EXPECT_TRUE(AtomicWrite(Parent / "Unrecorded" / "sub" / "a.json", "ok"));
    EXPECT_TRUE(SafeFs::Rename(Parent / "Unrecorded" / "sub" / "a.json", Parent / "Unrecorded" / "sub" / "b.json", false));
    RemoveDirectoryW((Parent / "Unrecorded").c_str());
}

TEST(SafeFs, RenameRefusesALinkedSourceAndNeverMovesItsTarget) {
    const auto Dir = Scratch("rename-source");
    const auto Elsewhere = Scratch("rename-source-elsewhere");
    WriteText(Elsewhere / "planted.txt", "x");
    ASSERT_TRUE(MakeJunction(Dir / "ytm-desktop", Elsewhere));
    const Result<void> Moved = SafeFs::Rename(Dir / "ytm-desktop", Dir / "Unrecorded", false);
    ASSERT_FALSE(Moved);
    EXPECT_EQ(Moved.error().Code, ErrorCode::InvalidState);
    EXPECT_FALSE(std::filesystem::exists(Dir / "Unrecorded"));
    EXPECT_EQ(ReadText(Elsewhere / "planted.txt"), "x");
    RemoveDirectoryW((Dir / "ytm-desktop").c_str());
}

TEST(SafeFs, RenameUnlinksAJunctionAtTheDestination) {
    const auto Dir = Scratch("rename-dest");
    const auto Elsewhere = Scratch("rename-dest-elsewhere");
    WriteText(Elsewhere / "keep.txt", "x");
    WriteText(Dir / "ytm.log", "log");
    ASSERT_TRUE(MakeJunction(Dir / "ytm.1.log", Elsewhere));
    ASSERT_TRUE(SafeFs::Rename(Dir / "ytm.log", Dir / "ytm.1.log", true));
    EXPECT_EQ(ReadText(Dir / "ytm.1.log"), "log");
    EXPECT_FALSE(SafeFs::IsReparsePoint(Dir / "ytm.1.log"));
    EXPECT_EQ(ReadText(Elsewhere / "keep.txt"), "x") << "the junction's target is untouched";
}

TEST(SafeFs, RenameReplacesAndRefusesWithoutReplace) {
    const auto Dir = Scratch("rename-plain");
    WriteText(Dir / "a", "A");
    WriteText(Dir / "b", "B");
    const Result<void> NoReplace = SafeFs::Rename(Dir / "a", Dir / "b", false);
    EXPECT_FALSE(NoReplace);
    EXPECT_EQ(ReadText(Dir / "b"), "B");
    ASSERT_TRUE(SafeFs::Rename(Dir / "a", Dir / "b", true));
    EXPECT_EQ(ReadText(Dir / "b"), "A");
    EXPECT_FALSE(std::filesystem::exists(Dir / "a"));
    EXPECT_EQ(SafeFs::Rename(Dir / "missing", Dir / "c", true).error().Code, ErrorCode::NotFound);
}

TEST(SafeFs, VerifyHandlePathCatchesAHandleThatLandedElsewhere) {
    const auto Root = Scratch("verify-root");
    SafeFs::AddTrustedRoot(Root);
    const auto Elsewhere = Scratch("verify-elsewhere");
    WriteText(Elsewhere / "f.txt", "x");
    WriteText(Root / "f.txt", "x");
    // What a swap between the name check and the open would produce: a handle to another file.
    const UniqueFileHandle Other(reinterpret_cast<std::intptr_t>(CreateFileW((Elsewhere / "f.txt").c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
                                                                             nullptr, OPEN_EXISTING, 0, nullptr)));
    ASSERT_TRUE(Other);
    EXPECT_FALSE(SafeFs::VerifyHandlePath(Other, Root / "f.txt"));
    const UniqueFileHandle Same(
        reinterpret_cast<std::intptr_t>(CreateFileW((Root / "f.txt").c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr)));
    ASSERT_TRUE(Same);
    EXPECT_TRUE(SafeFs::VerifyHandlePath(Same, Root / "f.txt"));
}

TEST(SafeFs, RemoveTreeNeverDescendsThroughAJunction) {
    const auto Dir = Scratch("remove-tree");
    const auto Elsewhere = Scratch("remove-tree-elsewhere");
    WriteText(Elsewhere / "precious.txt", "x");
    WriteText(Dir / "profile" / "Default" / "Cookies", "c");
    ASSERT_TRUE(MakeJunction(Dir / "profile" / "Default" / "link", Elsewhere));
    ASSERT_TRUE(SafeFs::RemoveTree(Dir / "profile"));
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::symlink_status(Dir / "profile")));
    EXPECT_EQ(ReadText(Elsewhere / "precious.txt"), "x");
    EXPECT_TRUE(SafeFs::RemoveTree(Dir / "profile")) << "missing is success";
}

TEST(SafeFs, CreateNewFileRefusesAFolderInTheWay) {
    const auto Dir = Scratch("folder-in-way");
    std::filesystem::create_directories(Dir / "x.tmp");
    EXPECT_FALSE(SafeFs::CreateNewFile(Dir / "x.tmp", FileAccess::WriteExclusive));
    EXPECT_TRUE(std::filesystem::is_directory(Dir / "x.tmp"));
}

TEST(SafeFs, LogFileIsCreatedFreshNotThroughAPlantedHardLink) {
    const auto Dir = Scratch("logger");
    WriteText(Dir / "victim.txt", "");
    // An empty ytm.log is not rotated, so the old ofstream(trunc) wrote straight into the link.
    ASSERT_TRUE(CreateHardLinkW((Dir / "ytm.log").c_str(), (Dir / "victim.txt").c_str(), nullptr));
    Logger& Log = Logger::GetLogger();
    ASSERT_TRUE(Log.EnableFileOutput(Dir, 64 * 1024, 3));
    YTM_LOG(LogCore, Warning, "safefs logger test line");
    Log.Flush();
    EXPECT_EQ(ReadText(Dir / "victim.txt"), "") << "nothing written through the hard link";
    EXPECT_NE(ReadText(Dir / "ytm.log").find("safefs logger test line"), std::string::npos);
}
