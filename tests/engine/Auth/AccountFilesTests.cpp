#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>

#include "engine/Public/Auth/AccountFiles.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;

namespace {
    void Touch(const std::filesystem::path& File, const std::string& Text = "x") {
        std::filesystem::create_directories(File.parent_path());
        std::ofstream(File, std::ios::binary) << Text;
    }

    /** A fresh data and cache folder pair for one test. */
    struct Folders {
        std::filesystem::path Root;
        std::filesystem::path Data;
        std::filesystem::path Cache;
        explicit Folders(const std::string& Name) : Root(Testing::TestTempDir(Name)), Data(Root / "data"), Cache(Root / "cache") {
            std::error_code Ec;
            std::filesystem::remove_all(Root, Ec); // plain files only: no junction is ever made here
            std::filesystem::create_directories(Data);
            std::filesystem::create_directories(Cache);
        }
    };

    constexpr const char* Key = "-0123456789abcdef";
} // namespace

// Own-code review 2026-11-28 (ADR-0224): RemoveAccount listed its files by hand and missed the
// v19 detail cache (`cache/details-<key>.json`, the account's albums, artists and subscribe
// states) and the history's quarantined copies. One list now names every file the binding uses.
TEST(AccountFiles, NamesEveryPerIdentityFileTheBindingUses) {
    const AccountFiles Files = AccountFiles::For(Key, "D:/data", "D:/cache");
    EXPECT_EQ(Files.Metadata, std::filesystem::path("D:/data") / "metadata-0123456789abcdef.json");
    EXPECT_EQ(Files.Queue, std::filesystem::path("D:/data") / "queue-0123456789abcdef.json");
    EXPECT_EQ(Files.Listening, std::filesystem::path("D:/data") / "listening-0123456789abcdef.db");
    EXPECT_EQ(Files.Pages, std::filesystem::path("D:/cache") / "pages-0123456789abcdef.json");
    EXPECT_EQ(Files.Details, std::filesystem::path("D:/cache") / "details-0123456789abcdef.json");
    const AccountFiles Legacy = AccountFiles::For("", "D:/data", "D:/cache");
    EXPECT_EQ(Legacy.Queue, std::filesystem::path("D:/data") / "queue.json");
    EXPECT_EQ(Legacy.Details, std::filesystem::path("D:/cache") / "details.json");
}

TEST(AccountFiles, RemovalDeletesTheDetailCacheAndQuarantinedCopiesButNothingElse) {
    const Folders F("account-files-removal");
    const AccountFiles Files = AccountFiles::For(Key, F.Data, F.Cache);
    const std::filesystem::path Mine[] = {
        Files.Metadata, Files.Queue, Files.Listening, Files.Pages, Files.Details,
        std::filesystem::path(Files.Listening) += "-wal", std::filesystem::path(Files.Listening) += "-shm",
        std::filesystem::path(Files.Queue) += ".corrupt",
        F.Data / "listening-0123456789abcdef.db.corrupt", F.Data / "listening-0123456789abcdef.db.v3.bak",
    };
    for (const auto& File : Mine) {
        Touch(File);
    }
    // Another account's files and the legacy owner's must stay.
    const AccountFiles Other = AccountFiles::For("-fedcba9876543210", F.Data, F.Cache);
    const AccountFiles Owner = AccountFiles::For("", F.Data, F.Cache);
    const std::filesystem::path Theirs[] = {Other.Queue, Other.Details, Owner.Queue, Owner.Listening, Owner.Details,
                                            F.Data / "listening.db.corrupt", F.Data / "listening-fedcba9876543210.db.v3.bak",
                                            F.Data / "settings.json", F.Data / "accounts.json"};
    for (const auto& File : Theirs) {
        Touch(File);
    }

    EXPECT_EQ(Files.DeleteAll(), static_cast<int>(std::size(Mine)));
    for (const auto& File : Mine) {
        EXPECT_FALSE(std::filesystem::exists(File)) << File.string();
    }
    for (const auto& File : Theirs) {
        EXPECT_TRUE(std::filesystem::exists(File)) << File.string();
    }
    EXPECT_EQ(Files.DeleteAll(), 0) << "nothing left: a second removal deletes nothing";
}

TEST(AccountFiles, RemovalNeverFollowsOrRemovesALink) {
    const Folders F("account-files-links");
    const AccountFiles Files = AccountFiles::For(Key, F.Data, F.Cache);
    const std::filesystem::path Outside = F.Root / "outside" / "precious.txt";
    Touch(Outside, "keep me");
    std::error_code Ec;
    std::filesystem::create_symlink(Outside, Files.Details, Ec);
    if (Ec) {
        GTEST_SKIP() << "symbolic links need Developer Mode or the privilege here: " << Ec.message();
    }
    EXPECT_EQ(Files.DeleteAll(), 0);
    EXPECT_TRUE(std::filesystem::exists(Outside));
    EXPECT_TRUE(std::filesystem::is_symlink(Files.Details)) << "the link itself is left for the user to see";
    std::filesystem::remove(Files.Details, Ec); // removes the link only
}
