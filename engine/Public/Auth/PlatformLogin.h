#pragma once
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <stop_token>
#include <string_view>

#include "engine/Public/Auth/CookieJar.h"
#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /** @brief What the platform's sign-in screen should do (Android LoginActivity, ADR-0258, ADR-0347). */
    enum class PlatformLoginMode {
        /** Google's sign-in page in the login WebView. */
        WebView,
        /** Google's add-account page (1.7.3): another account joins the same session. */
        AddAccount,
        /** The system file picker for a cookies.txt export (ACTION_OPEN_DOCUMENT); no WebView. */
        CookiesFile,
    };

    /**
     * @brief The meeting point between the engine's sign-in (`RunInteractiveLogin` on Android) and
     *        a sign-in screen the engine doesn't own (ADR-0347).
     *
     * On Android the WebView lives in a Kotlin activity. `Engine::SignIn` runs `RunInteractiveLogin`
     * on its login thread, which calls Run(): the registered launcher opens the activity, and Run
     * waits until the activity delivers the session (DeliverCookieHeader / DeliverCookiesFile),
     * gives up (Cancel), the stop token fires (sign-out) or the timeout passes. The cookies then
     * take the desktop path unchanged: `CredentialStore::Save`, the identity reset, the sync.
     *
     * Rules:
     * - A delivery is accepted only while a Run waits, and only once: the platform UI can't store
     *   a session on its own, and a late or second delivery is refused.
     * - Only youtube.com session cookies pass: a header must hold a signed-in session
     *   (CookieJar::HasSignedInSession); a cookies.txt goes through the desktop's
     *   CookieJar::ParseNetscapeFile (youtube.com only, expired and invalid lines dropped).
     * - Cookie values are secrets: never logged (only counts are); the JNI layer wipes its copies.
     *
     * Thread-safe. One process-wide instance (Get()); tests build their own.
     * @see docs/engine/AUTH.md "Android"
     */
    class PlatformLogin {
    public:
        /** Opens the sign-in screen; false if it couldn't be shown. Called on the engine's login thread. */
        using Launcher = std::function<bool(PlatformLoginMode Mode)>;
        /** Wipes the WebView profile (cookies, storage, cache, `app_webview/`); true if it is gone. */
        using ProfileWiper = std::function<bool()>;
        /** Closes the sign-in screen when the engine stops waiting (sign-out, timeout). */
        using Closer = std::function<void()>;

        PlatformLogin();
        ~PlatformLogin();
        PlatformLogin(const PlatformLogin&) = delete;
        PlatformLogin& operator=(const PlatformLogin&) = delete;

        /** @brief The process-wide instance the Android `RunInteractiveLogin` uses. */
        static PlatformLogin& Get();

        /** @brief Registers (or clears, with nullptr) the platform's launcher. */
        void SetLauncher(Launcher InLauncher);
        /** @brief Registers (or clears) the platform's profile wiper. */
        void SetProfileWiper(ProfileWiper InWiper);
        /** @brief Registers (or clears) what closes the screen when a Run ends without a delivery or Cancel. */
        void SetCloser(Closer InCloser);

        /**
         * @brief Makes the next Run open the cookies.txt picker instead of the WebView (the UI's
         *        "Import cookies.txt"). Consumed by that Run; a WebView sign-in clears it.
         */
        void RequestCookiesFileNext();

        /**
         * @brief Opens the sign-in screen and waits for its result.
         * @param bAddAccount Google's add-account page (ignored for a cookies.txt import).
         * @param Stop Sign-out while waiting: the result is Cancelled.
         * @param Timeout How long to wait at most.
         * @return The session; InvalidState if no launcher is registered or a Run already waits;
         *         Unknown if the launcher failed; Cancelled if the user backed out or Stop fired;
         *         Timeout. On Stop and Timeout the registered closer closes the screen.
         */
        Result<CookieJar> Run(bool bAddAccount, std::stop_token Stop, std::chrono::milliseconds Timeout);

        /** @brief True while a Run waits for a delivery. */
        bool IsWaiting() const;
        /** @brief The mode of the Run that waits now (WebView if none). */
        PlatformLoginMode GetWaitingMode() const;

        /**
         * @brief The login WebView's `CookieManager.getCookie("https://music.youtube.com")`.
         * @return InvalidState if no Run waits; NotSignedIn if the header holds no signed-in
         *         session (the activity keeps waiting); success hands the jar to Run.
         */
        Result<void> DeliverCookieHeader(std::string_view Header);
        /**
         * @brief The bytes of a cookies.txt the user picked (read once, in memory).
         * @return InvalidState if no Run waits; ParseError (no YouTube cookies) or NotSignedIn
         *         (cookies, but no session) leave the Run waiting, so the user can pick another file.
         */
        Result<void> DeliverCookiesFile(std::string_view Content, std::int64_t NowUnixSeconds);
        /** @brief The user left the sign-in screen: the waiting Run returns Cancelled. */
        void Cancel();

        /**
         * @brief Sign-out's profile wipe. Success when no wiper is registered (no WebView in this
         *        process: ytm-cli, tests); IoError if the wiper reports the profile survived.
         */
        Result<void> WipeProfile();

        /**
         * @brief Parses a `Cookie` header ("a=1; b=2"): names and values are trimmed of spaces;
         *        a pair without '=', with an empty name, a control character, or a name with '='
         *        or a space is dropped. At most 16 KiB and 200 pairs are read. Public for tests.
         */
        static CookieJar ParseCookieHeader(std::string_view Header);

        /** @brief Largest cookies.txt accepted (1 MiB). */
        static constexpr std::size_t MaxCookiesFileBytes = 1024 * 1024;

    private:
        struct State;
        /** Waiters, deliveries and the registered callbacks. */
        std::unique_ptr<State> S;
    };
} // namespace unsignedhx
