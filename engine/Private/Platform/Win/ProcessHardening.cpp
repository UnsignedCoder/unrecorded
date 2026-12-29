#include "engine/Public/Core/ProcessHardening.h"

#include <array>
#include <cwctype>
#include <string_view>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <delayimp.h>

#include <cstdlib>

#include "engine/Public/Core/LogCategories.h"

// Windows half of ProcessHardening (ADR-0251): DLL search order, preloaded system DLLs, the image
// load policy, the loader environment and the delay-load hook. IsLoaderEnvironmentVariable is
// portable (Private/Core/ProcessHardening.cpp).

namespace unsignedhx {

namespace {
    /** UTF-16 to UTF-8. */
    std::string Narrow(const std::wstring_view Wide) {
        if (Wide.empty()) {
            return {};
        }
        const int Size = WideCharToMultiByte(CP_UTF8, 0, Wide.data(), static_cast<int>(Wide.size()), nullptr, 0, nullptr, nullptr);
        std::string Out(static_cast<std::size_t>(Size), '\0');
        WideCharToMultiByte(CP_UTF8, 0, Wide.data(), static_cast<int>(Wide.size()), Out.data(), Size, nullptr, nullptr);
        return Out;
    }

    /**
     * System DLLs imported by Qt modules that load after main() (qwindows: dwmapi, d3d9,
     * uxtheme, winmm, wtsapi32, mscms, uiautomationcore; qschannelbackend: ncrypt, secur32;
     * QtQuick native style: uxtheme), from `dumpbin /dependents` on the deployed folder.
     */
    constexpr std::array<const wchar_t*, 9> PreloadedSystemLibraries = {
        L"dwmapi.dll", L"d3d9.dll", L"uxtheme.dll", L"winmm.dll", L"wtsapi32.dll", L"mscms.dll", L"uiautomationcore.dll", L"ncrypt.dll", L"secur32.dll"};

    /** Loads a bare-named system DLL from System32 only (wide form, used by the hook and HardenProcess). */
    void* LoadSystemLibraryW(const std::wstring_view FileName) {
        if (FileName.empty() || FileName.size() > MAX_PATH || FileName.find_first_of(L"\\/:") != std::wstring_view::npos) {
            return nullptr;
        }
        const std::wstring Name(FileName);
        return LoadLibraryExW(Name.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    }
} // namespace

void* LoadSystemLibrary(const std::string_view FileName) {
    // DLL names are ASCII; anything else is refused rather than guessed at.
    std::wstring Wide;
    for (const char Character : FileName) {
        if (static_cast<unsigned char>(Character) >= 0x80) {
            return nullptr;
        }
        Wide.push_back(static_cast<wchar_t>(Character));
    }
    return LoadSystemLibraryW(Wide);
}

std::string LoadedModulePath(const std::string_view FileName) {
    const std::wstring Name(FileName.begin(), FileName.end()); // module names are ASCII
    const HMODULE Module = GetModuleHandleW(Name.c_str());
    if (!Module) {
        return {};
    }
    std::wstring Path(MAX_PATH * 2, L'\0');
    const DWORD Length = GetModuleFileNameW(Module, Path.data(), static_cast<DWORD>(Path.size()));
    Path.resize(Length);
    for (wchar_t& Character : Path) {
        Character = static_cast<wchar_t>(std::towlower(Character));
    }
    return Narrow(Path);
}

std::vector<std::string> ClearLoaderEnvironment() {
    std::vector<std::string> Removed;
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
            if (const std::wstring_view Name = Line.substr(0, Equals); IsLoaderEnvironmentVariable(Narrow(Name))) {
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
        Removed.push_back(Narrow(Name));
    }
    return Removed;
}

void HardenProcess() {
    // Each is logged when it fails (ADR-0238): the process still runs, but the log must say the
    // default search order (or heap behaviour) applies.
    if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)) {
        YTM_LOG(LogCore, Warning, "Safe DLL search order not applied (error {})", GetLastError());
    }
    if (!SetDllDirectoryW(L"")) {
        YTM_LOG(LogCore, Warning, "DLL directory not cleared (error {})", GetLastError());
    }
    if (!HeapSetInformation(nullptr, HeapEnableTerminationOnCorruption, nullptr, 0)) {
        YTM_LOG(LogCore, Warning, "Heap termination on corruption not enabled (error {})", GetLastError());
    }
    // M9-20: Qt loads its platform plugin and TLS backend after main(), and their import
    // tables name system DLLs that aren't KnownDLLs. Loading those from System32 now means
    // the later imports bind to the already-loaded module (the loader matches by base name),
    // so a same-named file planted next to the exe is never mapped. Measured: setting
    // PreferSystem32Images at runtime does not change name-based loads (it only works at
    // process creation), so it isn't relied on.
    for (const wchar_t* Name : PreloadedSystemLibraries) {
        LoadSystemLibraryW(Name);
    }
    // Never map images from network shares or files with a low integrity label.
    PROCESS_MITIGATION_IMAGE_LOAD_POLICY ImageLoad{};
    ImageLoad.NoRemoteImages = 1;
    ImageLoad.NoLowMandatoryLabelImages = 1;
    if (!SetProcessMitigationPolicy(ProcessImageLoadPolicy, &ImageLoad, sizeof(ImageLoad))) {
        YTM_LOG(LogCore, Warning, "Image load policy not applied (error {})", GetLastError());
    }
    for (const std::string& Name : ClearLoaderEnvironment()) {
        YTM_LOG(LogCore, Warning, "Ignored environment variable {} (it can redirect what the app loads)", Name);
    }
}

} // namespace unsignedhx

namespace {
    /**
     * Delay-load hook (M9-08): every delay-loaded import is a system DLL, so it comes from
     * System32 only. When System32 has no loadable copy (or the name carries a path), the hook
     * fails the load itself with delayimp's own "module not found" exception. Returning null
     * would hand the name to delayimp's fallback, `LoadLibraryEx(Name, nullptr, 0)`, whose
     * default search includes the application folder, where a planted DLL would load (ADR-0238).
     */
    FARPROC WINAPI OnDelayLoad(const unsigned Notification, PDelayLoadInfo Info) {
        if (Notification != dliNotePreLoadLibrary || !Info || !Info->szDll) {
            return nullptr;
        }
        if (void* Module = unsignedhx::LoadSystemLibrary(std::string_view(Info->szDll))) {
            return reinterpret_cast<FARPROC>(Module);
        }
        // What delayimp raises when its own LoadLibrary fails, so a caller's handler sees the usual code.
        Info->dwLastError = GetLastError() != ERROR_SUCCESS ? GetLastError() : ERROR_MOD_NOT_FOUND;
        ULONG_PTR Argument = reinterpret_cast<ULONG_PTR>(Info);
        RaiseException(VcppException(ERROR_SEVERITY_ERROR, ERROR_MOD_NOT_FOUND), 0, 1, &Argument);
        return nullptr;
    }
} // namespace

// The linker's delay-load helper (delayimp.lib) calls this before each LoadLibrary.
extern "C" const PfnDliHook __pfnDliNotifyHook2 = OnDelayLoad;
