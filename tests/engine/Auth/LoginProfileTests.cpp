#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <thread>

#include "engine/Public/Auth/LoginWindow.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    /** A fake profile folder with a nested "Cookies" file. */
    std::filesystem::path MakeFakeProfile(const char* Name) {
        const auto Dir = std::filesystem::temp_directory_path() / std::format("ytm-{}-{}", Name, std::chrono::steady_clock::now().time_since_epoch().count());
        std::filesystem::create_directories(Dir / "EBWebView" / "Default" / "Network");
        std::ofstream(Dir / "EBWebView" / "Default" / "Network" / "Cookies") << "not a real cookie store";
        return Dir;
    }
} // namespace

TEST(LoginProfile, MissingFolderIsSuccess) {
    const auto Dir = std::filesystem::temp_directory_path() / "ytm-no-such-profile-folder";
    std::filesystem::remove_all(Dir);
    EXPECT_TRUE(RemoveProfileDirectory(Dir, 1, 0ms));
    EXPECT_TRUE(DeleteLoginProfile(Dir)); // never starts WebView2 for a folder that isn't there
}

#ifdef _WIN32
// Chromium keeps files open for a moment after the browser exits: the retry loop rides that out.
TEST(LoginProfile, RetriesUntilALockedFileIsReleased) {
    const auto Dir = MakeFakeProfile("profile-retry");
    const auto Locked = Dir / "EBWebView" / "Default" / "Network" / "Cookies";
    HANDLE Handle = CreateFileW(Locked.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(Handle, INVALID_HANDLE_VALUE);
    std::jthread Releaser([Handle] {
        std::this_thread::sleep_for(300ms);
        CloseHandle(Handle);
    });
    EXPECT_TRUE(RemoveProfileDirectory(Dir, 40, 50ms));
    EXPECT_FALSE(std::filesystem::exists(Dir));
}

// A file that stays locked is reported, not silently ignored.
TEST(LoginProfile, ReportsAFolderThatCannotBeDeleted) {
    const auto Dir = MakeFakeProfile("profile-stuck");
    const auto Locked = Dir / "EBWebView" / "Default" / "Network" / "Cookies";
    HANDLE Handle = CreateFileW(Locked.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(Handle, INVALID_HANDLE_VALUE);
    const Result<void> Removed = RemoveProfileDirectory(Dir, 3, 10ms);
    ASSERT_FALSE(Removed);
    EXPECT_EQ(Removed.error().Code, ErrorCode::IoError);
    EXPECT_TRUE(std::filesystem::exists(Locked));
    CloseHandle(Handle);
    EXPECT_TRUE(RemoveProfileDirectory(Dir, 1, 0ms));
}
#endif
