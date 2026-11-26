#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <optional>
#include <string>

#include "engine/Public/Core/ProcessHardening.h"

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

TEST(ProcessHardening, MatchesLoaderVariablesCaseInsensitively) {
    for (const wchar_t* Name : {L"QT_PLUGIN_PATH", L"QT_QPA_PLATFORM_PLUGIN_PATH", L"QT_QPA_PLATFORM", L"qt_quick_backend", L"QML_IMPORT_PATH",
                                L"QML2_IMPORT_PATH", L"QML_DISABLE_DISK_CACHE", L"WEBVIEW2_BROWSER_EXECUTABLE_FOLDER", L"WEBVIEW2_USER_DATA_FOLDER",
                                L"WebView2_Additional_Browser_Arguments", L"WEBVIEW2_RELEASE_CHANNEL_PREFERENCE"}) {
        EXPECT_TRUE(IsLoaderEnvironmentVariable(Name));
    }
    for (const wchar_t* Name : {L"PATH", L"APPDATA", L"YTM_DESKTOP_HOME", L"QTDIR", L"MY_QT_PATH", L"WEBVIEW", L"WEBVIEW2", L"Q", L""}) {
        EXPECT_FALSE(IsLoaderEnvironmentVariable(Name));
    }
}

#ifdef _WIN32
namespace {
    /** The C runtime's copy of a variable (what Qt's qgetenv reads), or nullopt if unset. */
    std::optional<std::wstring> CrtEnv(const wchar_t* Name) {
        wchar_t* Value = nullptr;
        std::size_t Length = 0;
        if (_wdupenv_s(&Value, &Length, Name) != 0 || !Value) {
            return std::nullopt;
        }
        std::wstring Out(Value);
        std::free(Value);
        return Out;
    }
} // namespace

TEST(ProcessHardening, ClearsLoaderVariablesFromBothEnvironmentCopies) {
    const wchar_t* Planted[] = {L"QT_PLUGIN_PATH", L"QML2_IMPORT_PATH", L"WEBVIEW2_BROWSER_EXECUTABLE_FOLDER", L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS",
                                L"webview2_user_data_folder"};
    for (const wchar_t* Name : Planted) {
        ASSERT_EQ(_wputenv_s(Name, L"C:\\attacker"), 0);
    }
    ASSERT_EQ(_wputenv_s(L"YTM_HARDENING_KEEP", L"1"), 0);

    const std::vector<std::string> Removed = ClearLoaderEnvironment();

    for (const wchar_t* Name : Planted) {
        EXPECT_FALSE(CrtEnv(Name)) << "CRT copy still has a variable";
        EXPECT_EQ(GetEnvironmentVariableW(Name, nullptr, 0), 0u) << "Win32 block still has a variable";
    }
    EXPECT_TRUE(std::ranges::find(Removed, std::string("QT_PLUGIN_PATH")) != Removed.end());
    EXPECT_TRUE(std::ranges::find(Removed, std::string("WEBVIEW2_BROWSER_EXECUTABLE_FOLDER")) != Removed.end());
    EXPECT_GE(Removed.size(), std::size(Planted));
    for (const std::string& Name : Removed) {
        EXPECT_EQ(Name.find("attacker"), std::string::npos) << "values must never be returned";
    }
    ASSERT_TRUE(CrtEnv(L"YTM_HARDENING_KEEP"));
    EXPECT_EQ(*CrtEnv(L"YTM_HARDENING_KEEP"), L"1");
    _wputenv_s(L"YTM_HARDENING_KEEP", L"");
}

TEST(ProcessHardening, HardenProcessRemovesWebView2Overrides) {
    ASSERT_EQ(_wputenv_s(L"WEBVIEW2_RELEASE_CHANNEL_PREFERENCE", L"1"), 0);
    ASSERT_EQ(_wputenv_s(L"QT_QPA_PLATFORM_PLUGIN_PATH", L"C:\\attacker"), 0);
    HardenProcess();
    EXPECT_FALSE(CrtEnv(L"WEBVIEW2_RELEASE_CHANNEL_PREFERENCE"));
    EXPECT_EQ(GetEnvironmentVariableW(L"QT_QPA_PLATFORM_PLUGIN_PATH", nullptr, 0), 0u);
}
#endif
