#pragma once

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
     *
     * @note DLLs the exe imports statically are resolved before main() runs. Those get
     *       covered at packaging time (Phase 9) with `/DEPENDENTLOADFLAG` and an app-local Qt.
     * @see docs/SECURITY.md (M0 security pass)
     */
    void HardenProcess();
} // namespace unsignedhx
