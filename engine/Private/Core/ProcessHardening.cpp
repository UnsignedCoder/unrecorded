#include "engine/Public/Core/ProcessHardening.h"

#include <array>
#include <cwctype>
#include <string_view>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdlib>
#endif

#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

namespace {
    bool StartsWithNoCase(const std::wstring_view Text, const std::wstring_view Prefix) {
        if (Text.size() < Prefix.size()) {
            return false;
        }
        for (std::size_t Index = 0; Index < Prefix.size(); ++Index) {
            if (std::towupper(Text[Index]) != std::towupper(Prefix[Index])) {
                return false;
            }
        }
        return true;
    }
} // namespace

bool IsLoaderEnvironmentVariable(const std::wstring_view Name) {
    constexpr std::array<std::wstring_view, 3> Prefixes = {L"QT_", L"QML", L"WEBVIEW2_"};
    for (const std::wstring_view Prefix : Prefixes) {
        if (StartsWithNoCase(Name, Prefix)) {
            return true;
        }
    }
    return false;
}

std::vector<std::string> ClearLoaderEnvironment() {
    std::vector<std::string> Removed;
#ifdef _WIN32
    // Collect first: the block is a snapshot, and removing while walking it is not allowed.
    std::vector<std::wstring> Names;
    if (LPWCH Block = GetEnvironmentStringsW(); Block) {
        for (const wchar_t* Entry = Block; *Entry; Entry += std::wcslen(Entry) + 1) {
            const std::wstring_view Line(Entry);
            // "=C:=C:\dir" entries are per-drive current directories, not variables.
            const std::size_t Equals = Line.find(L'=', 1);
            if (Line.front() == L'=' || Equals == std::wstring_view::npos) {
                continue;
            }
            if (const std::wstring_view Name = Line.substr(0, Equals); IsLoaderEnvironmentVariable(Name)) {
                Names.emplace_back(Name);
            }
        }
        FreeEnvironmentStringsW(Block);
    }
    for (const std::wstring& Name : Names) {
        // _wputenv_s with an empty value deletes the variable from the CRT copies (what Qt's
        // qgetenv reads) and from the Win32 block (what the WebView2 loader reads).
        _wputenv_s(Name.c_str(), L"");
        SetEnvironmentVariableW(Name.c_str(), nullptr);
        const int Size = WideCharToMultiByte(CP_UTF8, 0, Name.data(), static_cast<int>(Name.size()), nullptr, 0, nullptr, nullptr);
        std::string Narrow(static_cast<std::size_t>(Size), '\0');
        WideCharToMultiByte(CP_UTF8, 0, Name.data(), static_cast<int>(Name.size()), Narrow.data(), Size, nullptr, nullptr);
        Removed.push_back(std::move(Narrow));
    }
#endif
    return Removed;
}

void HardenProcess() {
#ifdef _WIN32
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    SetDllDirectoryW(L"");
    HeapSetInformation(nullptr, HeapEnableTerminationOnCorruption, nullptr, 0);
#endif
    for (const std::string& Name : ClearLoaderEnvironment()) {
        YTM_LOG(LogCore, Warning, "Ignored environment variable {} (it can redirect what the app loads)", Name);
    }
}

} // namespace unsignedhx
