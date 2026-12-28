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
#include <dbghelp.h>
#include <delayimp.h>

#include <cwctype>
#pragma comment(lib, "dbghelp.lib")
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

namespace {
    /** Lower-cased System32 folder with a trailing backslash. */
    std::wstring SystemFolder() {
        wchar_t Buffer[MAX_PATH];
        const UINT Length = GetSystemDirectoryW(Buffer, MAX_PATH);
        std::wstring Out(Buffer, Length);
        for (wchar_t& Character : Out) {
            Character = static_cast<wchar_t>(std::towlower(Character));
        }
        return Out + L"\\";
    }
} // namespace

TEST(ProcessHardening, LoadSystemLibraryRefusesPathsAndLoadsFromSystem32) {
    EXPECT_EQ(LoadSystemLibrary(L""), nullptr);
    EXPECT_EQ(LoadSystemLibrary(L"..\\dbghelp.dll"), nullptr);
    EXPECT_EQ(LoadSystemLibrary(L"C:\\attacker\\dbghelp.dll"), nullptr);
    EXPECT_EQ(LoadSystemLibrary(L"sub/dbghelp.dll"), nullptr);
    EXPECT_EQ(LoadSystemLibrary(L"c:dbghelp.dll"), nullptr);
    EXPECT_EQ(LoadSystemLibrary(L"no-such-library-ytm.dll"), nullptr);
    ASSERT_NE(LoadSystemLibrary(L"wintrust.dll"), nullptr);
    EXPECT_TRUE(LoadedModulePath(L"wintrust.dll").starts_with(SystemFolder()));
}

// M9-08: dbghelp.dll is delay-loaded by every executable that links the engine; the first
// call goes through the hook, which loads it from System32 only (never the exe's folder).
TEST(ProcessHardening, DelayLoadedImportsComeFromSystem32) {
    const API_VERSION* Version = ImagehlpApiVersion(); // first call into dbghelp
    ASSERT_NE(Version, nullptr);
    const std::wstring Path = LoadedModulePath(L"dbghelp.dll");
    ASSERT_FALSE(Path.empty());
    EXPECT_TRUE(Path.starts_with(SystemFolder())) << "dbghelp came from outside System32";
}

namespace {
    /** Calls the delay-load hook as delayimp would; the SEH code it raised, or 0. No C++ objects here (__try). */
    DWORD CallDelayLoadHook(PDelayLoadInfo Info, FARPROC& OutResult) {
        __try {
            OutResult = __pfnDliNotifyHook2(dliNotePreLoadLibrary, Info);
            return 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return GetExceptionCode();
        }
    }
} // namespace

// ADR-0238: returning null from the hook handed the name to delayimp's fallback
// LoadLibraryEx(Name, nullptr, 0), which searches the exe's folder. The hook now fails the load
// itself with delayimp's "module not found" exception, so a DLL that is only next to the exe never maps.
TEST(ProcessHardening, ADelayLoadMissingFromSystem32FailsInsteadOfSearchingTheExeFolder) {
    wchar_t ExePath[MAX_PATH];
    const DWORD Length = GetModuleFileNameW(nullptr, ExePath, MAX_PATH);
    std::wstring Planted(ExePath, Length);
    Planted = Planted.substr(0, Planted.find_last_of(L'\\') + 1) + L"ytm-planted-delayload.dll";
    ASSERT_TRUE(CopyFileW((SystemFolder() + L"version.dll").c_str(), Planted.c_str(), FALSE));

    DelayLoadInfo Info{};
    Info.cb = sizeof(Info);
    Info.szDll = "ytm-planted-delayload.dll";
    FARPROC Result = nullptr;
    const DWORD Code = CallDelayLoadHook(&Info, Result);
    const bool bLoaded = GetModuleHandleW(L"ytm-planted-delayload.dll") != nullptr;
    DeleteFileW(Planted.c_str());
    EXPECT_EQ(Code, static_cast<DWORD>(VcppException(ERROR_SEVERITY_ERROR, ERROR_MOD_NOT_FOUND))) << "null would fall back to the exe folder";
    EXPECT_EQ(Result, nullptr);
    EXPECT_FALSE(bLoaded);

    // A system DLL still loads, from System32.
    DelayLoadInfo System{};
    System.cb = sizeof(System);
    System.szDll = "wintrust.dll";
    ASSERT_EQ(CallDelayLoadHook(&System, Result), 0u);
    EXPECT_NE(Result, nullptr);
}

// M9-20: after HardenProcess a system DLL name loaded later (as a Qt plugin's imports are)
// comes from System32 even with a same-named file planted next to the exe.
TEST(ProcessHardening, PlantedCopyNextToTheExeLosesToSystem32) {
    // wtsapi32.dll: imported by Qt's platform plugin, not a KnownDLL. The "planted" copy is a
    // different real DLL renamed, so a wrong load is visible from its path.
    wchar_t ExePath[MAX_PATH];
    const DWORD Length = GetModuleFileNameW(nullptr, ExePath, MAX_PATH);
    std::wstring Planted(ExePath, Length);
    Planted = Planted.substr(0, Planted.find_last_of(L'\\') + 1) + L"wtsapi32.dll";
    ASSERT_TRUE(CopyFileW((SystemFolder() + L"version.dll").c_str(), Planted.c_str(), FALSE));
    HardenProcess();
    PROCESS_MITIGATION_IMAGE_LOAD_POLICY Policy{};
    EXPECT_TRUE(GetProcessMitigationPolicy(GetCurrentProcess(), ProcessImageLoadPolicy, &Policy, sizeof(Policy)));
    EXPECT_EQ(Policy.NoRemoteImages, 1u);
    const HMODULE Loaded = LoadLibraryW(L"wtsapi32.dll"); // how a plugin's import resolves it
    const std::wstring From = LoadedModulePath(L"wtsapi32.dll");
    if (Loaded) {
        FreeLibrary(Loaded);
    }
    DeleteFileW(Planted.c_str());
    ASSERT_NE(Loaded, nullptr);
    EXPECT_TRUE(From.starts_with(SystemFolder())) << "the planted copy was loaded";
}
#endif
