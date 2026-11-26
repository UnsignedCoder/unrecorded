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
     * - Environment variables that redirect code loading are removed before Qt or WebView2
     *   reads them (ClearLoaderEnvironment). Their names, never their values, are logged.
     *
     * @note DLLs the exe imports statically are resolved before main() runs. Those get
     *       covered at packaging time (Phase 9) with `/DEPENDENTLOADFLAG` and an app-local Qt.
     * @see docs/SECURITY.md (M0 and M6 security passes)
     */
    void HardenProcess();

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
     * @param Name Variable name (without `=value`).
     */
    bool IsLoaderEnvironmentVariable(std::wstring_view Name);

    /**
     * @brief Removes every variable matched by IsLoaderEnvironmentVariable from the process
     *        environment, in both the Win32 block and the C runtime's copy (Qt reads the latter).
     *
     * @return The removed names, UTF-8, for logging. Values are never returned.
     * @note No-op returning an empty list off Windows.
     */
    std::vector<std::string> ClearLoaderEnvironment();
} // namespace unsignedhx
