#pragma once
#include <filesystem>
#include <string>

#include "engine/Public/Auth/CookieJar.h"
#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /** @brief Options for the interactive Google sign-in window. */
    struct LoginOptions {
        /**
         * WebView2 profile folder. Persisted so Google recognises the device (fewer 2FA
         * prompts). Chromium encrypts its own cookie store with DPAPI. Deleted on sign-out.
         */
        std::filesystem::path ProfileDirectory;
        /** Window title. */
        std::wstring Title = L"Sign in to YouTube Music";
    };

    /**
     * @brief Shows a minimal WebView2 window where the user signs in to Google, and returns
     *        the music.youtube.com session cookies once YouTube Music loads.
     *
     * The user types their own credentials. The app never sees or stores the password,
     * only the resulting session cookies, which go to CredentialStore (DPAPI).
     *
     * Lockdown (docs/engine/FALLBACK_PLAYER.md shares these rules):
     * - top-level navigation only to https google.com / youtube.com (and subdomains);
     *   anything else is cancelled and logged by host
     * - new windows denied; DevTools, host objects and web messages disabled
     * - the window closes as soon as a signed-in session is captured
     *
     * Blocks the calling thread with its own message loop (it initialises COM as STA on that thread).
     *
     * @return Cookies on success; Cancelled if the user closes the window; WebViewOutdated if
     *         the runtime is missing or older than WebView2Runtime::MinimumVersion (checked
     *         before any window opens); Unknown if WebView2 fails to start.
     * @note Google may refuse sign-in in embedded browsers. The fallback is importing a
     *       cookies.txt (`ytm-cli login-import`). See docs/engine/AUTH.md.
     */
    Result<CookieJar> RunInteractiveLogin(const LoginOptions& Options);

    /** @brief Deletes the WebView2 login profile (part of sign-out). */
    void DeleteLoginProfile(const std::filesystem::path& ProfileDirectory);

    /** @brief True if the URL is an https URL on an allowed sign-in host. Public for tests. */
    bool IsAllowedLoginNavigation(std::wstring_view Url);
} // namespace unsignedhx
