#include "engine/Public/Auth/LoginWindow.h"

#include "engine/Public/Auth/PlatformLogin.h"

// Android half of LoginWindow (ADR-0258, ADR-0347). The sign-in screen is the app's LoginActivity
// (a WebView in Kotlin); the engine reaches it through PlatformLogin, which the app's JNI layer
// (app/android/native/WebJni.cpp) wires to the activity and to the WebView profile wipe.
// IsAllowedLoginNavigation stays portable (Private/Auth/LoginPolicy.cpp).

namespace unsignedhx {

namespace {
    /** Long enough for a password manager, 2-step verification and a slow network; the activity
     *  cancels sooner when the user leaves it. */
    constexpr std::chrono::minutes LoginTimeout{30};
} // namespace

Result<CookieJar> RunInteractiveLogin(const LoginOptions& Options) {
    return PlatformLogin::Get().Run(Options.bAddAccount, Options.StopToken, LoginTimeout);
}

Result<void> DeleteLoginProfile(const std::filesystem::path&) {
    // Android's WebView profile is the app's `app_webview/`, not a folder the engine names.
    return PlatformLogin::Get().WipeProfile();
}

} // namespace unsignedhx
