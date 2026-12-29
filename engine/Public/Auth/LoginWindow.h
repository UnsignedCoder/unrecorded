#pragma once
#include <chrono>
#include <filesystem>
#include <stop_token>
#include <string>
#include <string_view>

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
        /** Window title (UTF-8). */
        std::string Title = "Sign in to YouTube Music";
        /** Closes the window when stop is requested (sign-out while it is open). The result is then Cancelled. */
        std::stop_token StopToken;
        /**
         * Start on Google's add-account page instead of the passive sign-in, so an already
         * signed-in profile can add another Google account (1.7.3). The session is saved once
         * YouTube Music loads afterwards; all of the profile's accounts share it (X-Goog-AuthUser).
         */
        bool bAddAccount = false;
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

    /**
     * @brief Wipes the WebView2 profile shared by the login window and the fallback player
     *        (part of sign-out), so no Google session survives on disk.
     *
     * 1. If the folder doesn't exist, nothing to do.
     * 2. If the runtime passes WebView2Runtime::CheckInstalled(), a hidden WebView2 is opened
     *    on the profile on a private STA thread, `ICoreWebView2Profile2::ClearBrowsingDataAll`
     *    runs (cookies, storage, cache, service workers, passwords, autofill), the controller
     *    is closed and the call waits for `BrowserProcessExited` (bounded by a timeout), so
     *    Chromium has released its files. A too-old runtime skips this step (logged).
     * 3. The folder is deleted with RemoveProfileDirectory (bounded retries: files stay locked
     *    briefly after the browser exits).
     *
     * @pre No login window or fallback player is open on this profile (the engine closes
     *      them first). Blocks for up to ~20 s; call it from a worker thread, never the GUI.
     * @param ProfileDirectory The profile folder (`<local>/webview2-login`).
     * @return An error (IoError) if the folder is still on disk at the end; clearing failures
     *         alone are logged, since deleting the folder removes the data anyway.
     */
    Result<void> DeleteLoginProfile(const std::filesystem::path& ProfileDirectory);

    /**
     * @brief Deletes a folder tree, retrying while files are still locked.
     * @param Directory Folder to delete (missing is success).
     * @param Attempts How many times to try (at least 1).
     * @param Delay Pause between attempts.
     * @return IoError with the last filesystem error if it still exists after every attempt.
     */
    Result<void> RemoveProfileDirectory(const std::filesystem::path& Directory, int Attempts = 20,
                                        std::chrono::milliseconds Delay = std::chrono::milliseconds(250));

    /**
     * @brief True if the URL (UTF-8) is an https URL on an allowed sign-in host. Portable
     *        (Private/Auth/LoginPolicy.cpp): the Android sign-in WebView applies the same list.
     */
    bool IsAllowedLoginNavigation(std::string_view Url);
} // namespace unsignedhx
