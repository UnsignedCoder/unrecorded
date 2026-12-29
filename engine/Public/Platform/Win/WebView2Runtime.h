#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief The WebView2 runtime gate shared by the login window and the fallback player.
     *
     * Both load google.com / youtube.com with the user's Google session in the profile, so a
     * runtime with a known exploited renderer bug is not acceptable. Before either creates a
     * WebView2 environment it calls CheckInstalled(); below MinimumVersion it refuses and
     * returns ErrorCode::WebViewOutdated, and the UI tells the user to update Edge WebView2.
     *
     * The comparison helpers are pure and unit-tested. CheckInstalled() asks the loader
     * (`GetAvailableCoreWebView2BrowserVersionString`) and requires both our parser and the
     * loader's own `CompareBrowserVersions` to agree that the runtime is new enough.
     *
     * @note Raise MinimumVersion at every milestone security pass when a newer Edge security
     *       release fixes an exploited bug (docs/SECURITY.md).
     * @see docs/engine/FALLBACK_PLAYER.md, docs/engine/AUTH.md, ADR-0022
     */
    namespace WebView2Runtime {
        /**
         * Oldest runtime we start: Edge 157.0.4341.46, the Stable release that picked up the fix
         * for CVE-2026-125350 (Chromium XML use-after-free, exploited in the wild; CISA KEV
         * 2026-11-10).
         */
        inline constexpr std::wstring_view MinimumVersion = L"157.0.4341.46";

        /** @brief Four numeric parts of a Chromium version (major.minor.build.patch). */
        using Version = std::array<std::uint32_t, 4>;

        /**
         * @brief Parses "157.0.4341.46", optionally followed by one space and a channel name of
         *        ASCII letters ("157.0.4341.46 beta", as non-stable runtimes report themselves).
         * @param Text Version string from the loader.
         * @return nullopt unless there are exactly four decimal parts, each fitting 32 bits.
         */
        std::optional<Version> ParseVersion(std::wstring_view Text);

        /**
         * @brief Three-way comparison of two version strings.
         * @return Negative, zero or positive like strcmp; nullopt if either fails to parse.
         */
        std::optional<int> CompareVersions(std::wstring_view Left, std::wstring_view Right);

        /** @brief True if Installed parses and is at least MinimumVersion. Unparseable fails closed. */
        bool IsSupportedVersion(std::wstring_view Installed);

        /** @brief The runtime to start: which version, and from where. */
        struct Installation {
            /** Runtime version (UTF-8), e.g. "158.0.4370.45". */
            std::string Version;
            /**
             * Folder of an app-local Fixed Version runtime, passed as browserExecutableFolder to
             * CreateCoreWebView2EnvironmentWithOptions. Empty means the system (Evergreen) runtime.
             */
            std::filesystem::path BrowserFolder;
            /** @brief The folder argument for environment creation (nullptr for Evergreen). */
            const wchar_t* FolderArgument() const { return BrowserFolder.empty() ? nullptr : BrowserFolder.c_str(); }
        };

        /**
         * @brief Where an app-local Fixed Version runtime is looked for: `WebView2Runtime\` next to
         *        the running executable. Only this folder is ever considered: no setting or
         *        environment variable can point the engine at another runtime (HardenProcess
         *        clears WEBVIEW2_BROWSER_EXECUTABLE_FOLDER for the same reason).
         */
        std::filesystem::path FixedRuntimeFolder();

        /**
         * @brief True if File carries a valid Authenticode signature whose signer is Microsoft
         *        Corporation (chain verified by WinVerifyTrust, signer name checked).
         */
        bool IsMicrosoftSigned(const std::filesystem::path& File);

        /**
         * @brief Picks the runtime and checks it against MinimumVersion.
         *
         * An app-local Fixed Version runtime (FixedRuntimeFolder) is preferred when its
         * msedgewebview2.exe is Microsoft-signed and new enough; otherwise the Evergreen runtime
         * is checked. A fixed runtime that is present but unsigned or too old is skipped with a
         * Warning, never used.
         * @return The chosen installation; WebViewOutdated if neither runtime is usable. The
         *         message names the versions.
         * @note Windows only. Cheap; call it right before every environment creation and pass
         *       Installation::FolderArgument() to CreateCoreWebView2EnvironmentWithOptions.
         */
        Result<Installation> CheckInstalled();
    } // namespace WebView2Runtime
} // namespace unsignedhx
