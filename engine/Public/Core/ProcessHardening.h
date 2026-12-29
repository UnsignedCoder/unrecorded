#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace unsignedhx {
    /**
     * @brief Applies process-wide security mitigations. Call it first thing in main().
     *
     * On Windows:
     * - DLL search is restricted to the application folder, System32 and explicitly added
     *   folders (`SetDefaultDllDirectories`). The current directory and PATH drop out, which
     *   blocks DLL planting and search-order hijacking (MITRE T1574.001) for anything loaded
     *   after startup (Qt plugins, codecs, WebView2 loader).
     * - The legacy current-directory search is removed (`SetDllDirectoryW(L"")`).
     * - Heap corruption terminates the process instead of continuing.
     * - The system DLLs that Qt's later-loaded plugins import (dwmapi, d3d9, uxtheme, winmm,
     *   wtsapi32, mscms, uiautomationcore, ncrypt, secur32) are loaded from System32 first,
     *   so those imports bind to them instead of a planted copy (M9-20). Images from network
     *   shares or with a low integrity label are refused (image load policy).
     * - Environment variables that redirect code loading are removed before Qt or WebView2
     *   reads them (ClearLoaderEnvironment). Their names, never their values, are logged.
     *
     * @note DLLs the exe imports statically are resolved before main() runs, app folder
     *       first. The system DLLs our own code imports that aren't KnownDLLs (dbghelp,
     *       dwmapi, bcrypt, crypt32, winhttp, wintrust, userenv, mfplat, mfreadwrite) are
     *       therefore delay-loaded, and the delay-load hook loads them from System32 only
     *       (M9-08, ADR-0056). The imports of Qt's own DLLs can't be changed that way; that
     *       residual is M9-20 in docs/SECURITY.md.
     *
     * Elsewhere (Android, POSIX) it only logs that there is nothing to do: app processes fork
     * from the zygote, the loader environment doesn't reach them, and the packaging rules
     * (`extractNativeLibs=false`, no dynamic code loading) take the place of the DLL rules
     * (ANDROID_PORTABILITY.md, ROADMAP 14.1.8).
     *
     * Implementations: `Private/Core/ProcessHardening.cpp` (portable),
     * `Private/Platform/Win/ProcessHardening.cpp`, `Private/Platform/Posix/ProcessHardening.cpp`.
     * @see docs/SECURITY.md (M0, M6 and M9 security passes)
     */
    void HardenProcess();

    /**
     * @brief Loads a system DLL from System32 only (`LOAD_LIBRARY_SEARCH_SYSTEM32`), never
     *        from the application folder, PATH or the current directory.
     *
     * The delay-load hook uses it for every delay-loaded import, so a copy of `dbghelp.dll`
     * planted next to the exe is never picked up.
     *
     * @param FileName A bare ASCII file name such as `"dbghelp.dll"`. Anything with a path
     *        separator or a drive is refused.
     * @return The module handle (owned by the process for its lifetime), or null.
     * @note Returns null off Windows.
     */
    void* LoadSystemLibrary(std::string_view FileName);

    /**
     * @brief Full path of the file a loaded module came from, lower-cased; empty if the
     *        module isn't loaded. For tests and the startup self-check.
     * @param FileName Module name such as `"dbghelp.dll"`.
     * @return UTF-8 path; empty off Windows.
     */
    std::string LoadedModulePath(std::string_view FileName);

    /**
     * @brief True if an environment variable of this name can redirect what the app loads
     *        or how WebView2 starts, so HardenProcess removes it.
     *
     * Matched case-insensitively (Windows environment names are): every `QT_*` (plugin
     * paths, `QT_QPA_PLATFORM_PLUGIN_PATH`, `QT_PLUGIN_PATH`, `QT_QUICK_BACKEND`, debug
     * switches), every `QML*` (`QML_IMPORT_PATH`, `QML2_IMPORT_PATH`, `QML_DISABLE_DISK_CACHE`,
     * debugger hooks) and every `WEBVIEW2_*` (`WEBVIEW2_BROWSER_EXECUTABLE_FOLDER`,
     * `WEBVIEW2_USER_DATA_FOLDER`, `WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS`,
     * `WEBVIEW2_RELEASE_CHANNEL_PREFERENCE`, ...). No allowlist: the shipped app sets none of
     * them, and tests that need one (`QT_QPA_PLATFORM=offscreen`) never call HardenProcess.
     *
     * @param Name Variable name (without `=value`), UTF-8 (the prefixes are ASCII).
     */
    bool IsLoaderEnvironmentVariable(std::string_view Name);

    /**
     * @brief Removes every variable matched by IsLoaderEnvironmentVariable from the process
     *        environment, in both the Win32 block and the C runtime's copy (Qt reads the latter).
     *
     * @return The removed names, UTF-8, for logging. Values are never returned.
     * @note No-op returning an empty list off Windows.
     */
    std::vector<std::string> ClearLoaderEnvironment();
} // namespace unsignedhx
