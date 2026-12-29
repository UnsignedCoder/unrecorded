#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/SafeFs.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;

// The handle-based SafeFs API the portable AtomicFile and Logger sit on (ADR-0251). Written
// against the public API only, so the same cases check the Win and the Posix implementation.

namespace {
    /** A fresh folder under the test home, registered as a trusted root. */
    std::filesystem::path Root(const char* Name) {
        const auto Dir = Testing::TestTempDir("ytm-safefs-handle") / Name;
        std::error_code Ec;
        std::filesystem::remove_all(Dir, Ec);
        std::filesystem::create_directories(Dir);
        SafeFs::AddTrustedRoot(Dir);
        return Dir;
    }

    std::span<const std::uint8_t> Bytes(const std::string_view Text) { return {reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()}; }

    std::string ReadText(const std::filesystem::path& Path) {
        std::ifstream File(Path, std::ios::binary);
        return {std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
    }
} // namespace

TEST(SafeFsHandle, UniqueFileHandleOwnsAndMoves) {
    UniqueFileHandle Empty;
    EXPECT_FALSE(Empty);
    EXPECT_EQ(Empty.Get(), UniqueFileHandle::Invalid);

    const auto Dir = Root("owns");
    Result<UniqueFileHandle> File = SafeFs::CreateNewFile(Dir / "a.tmp", FileAccess::WriteExclusive);
    ASSERT_TRUE(File) << File.error().ToString();
    EXPECT_TRUE(*File);
    EXPECT_EQ(File->GetPath(), Dir / "a.tmp");

    UniqueFileHandle Moved = std::move(*File);
    EXPECT_TRUE(Moved);
    EXPECT_FALSE(*File) << "a moved-from handle owns nothing";
    Moved.Reset();
    EXPECT_FALSE(Moved);
}

TEST(SafeFsHandle, WriteFlushAndRenameReplaceTheTarget) {
    const auto Dir = Root("rename");
    {
        std::ofstream(Dir / "target.json", std::ios::binary) << "old";
    }
    Result<UniqueFileHandle> File = SafeFs::CreateNewFile(Dir / "target.json.tmp", FileAccess::WriteExclusive);
    ASSERT_TRUE(File);
    ASSERT_TRUE(SafeFs::WriteAll(*File, Bytes("new contents")));
    ASSERT_TRUE(SafeFs::Flush(*File));
    const Result<void> Renamed = SafeFs::RenameHandle(*File, Dir / "target.json", true);
    ASSERT_TRUE(Renamed) << Renamed.error().ToString();
    File->Reset();
    EXPECT_EQ(ReadText(Dir / "target.json"), "new contents");
    EXPECT_FALSE(std::filesystem::exists(Dir / "target.json.tmp"));
}

TEST(SafeFsHandle, RenameWithoutReplaceKeepsAnExistingTarget) {
    const auto Dir = Root("no-replace");
    {
        std::ofstream(Dir / "kept.txt", std::ios::binary) << "keep me";
    }
    Result<UniqueFileHandle> File = SafeFs::CreateNewFile(Dir / "other.tmp", FileAccess::WriteExclusive);
    ASSERT_TRUE(File);
    EXPECT_FALSE(SafeFs::RenameHandle(*File, Dir / "kept.txt", false));
    EXPECT_EQ(ReadText(Dir / "kept.txt"), "keep me");
}

TEST(SafeFsHandle, DeleteOpenFileRemovesOnlyThatFile) {
    const auto Dir = Root("delete");
    Result<UniqueFileHandle> File = SafeFs::CreateNewFile(Dir / "gone.tmp", FileAccess::WriteExclusive);
    ASSERT_TRUE(File);
    {
        std::ofstream(Dir / "neighbour.txt", std::ios::binary) << "x";
    }
    SafeFs::DeleteOpenFile(*File);
    File->Reset();
    EXPECT_FALSE(std::filesystem::exists(Dir / "gone.tmp"));
    EXPECT_TRUE(std::filesystem::exists(Dir / "neighbour.txt"));
}

TEST(SafeFsHandle, AppendSharedAppendsAndCreatesFresh) {
    const auto Dir = Root("append");
    {
        std::ofstream(Dir / "app.log", std::ios::binary) << "stale";
    }
    Result<UniqueFileHandle> Log = SafeFs::CreateNewFile(Dir / "app.log", FileAccess::AppendShared);
    ASSERT_TRUE(Log) << Log.error().ToString();
    ASSERT_TRUE(SafeFs::WriteAll(*Log, Bytes("one\n")));
    ASSERT_TRUE(SafeFs::WriteAll(*Log, Bytes("two\n")));
    ASSERT_TRUE(SafeFs::Flush(*Log));
    EXPECT_EQ(ReadText(Dir / "app.log"), "one\ntwo\n") << "a fresh file, never the old contents";
}

TEST(SafeFsHandle, CreateNewFileRefusesAFolderInTheWay) {
    const auto Dir = Root("folder");
    std::filesystem::create_directories(Dir / "busy.tmp" / "child");
    EXPECT_FALSE(SafeFs::CreateNewFile(Dir / "busy.tmp", FileAccess::WriteExclusive));
    EXPECT_TRUE(std::filesystem::is_directory(Dir / "busy.tmp" / "child")) << "a real folder is never removed";
}

TEST(SafeFsHandle, AtomicFileWritesThroughTheHandleApi) {
    const auto Dir = Root("atomic");
    const std::vector<std::uint8_t> Data = {'h', 'e', 'l', 'l', 'o'};
    ASSERT_TRUE(WriteFileAtomic(Dir / "data.bin", Data));
    EXPECT_EQ(ReadText(Dir / "data.bin"), "hello");
    for (const auto& Entry : std::filesystem::directory_iterator(Dir)) {
        EXPECT_EQ(Entry.path().filename(), "data.bin") << "no temp file left behind";
    }
}
