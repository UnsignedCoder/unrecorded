#include "engine/Public/Auth/LoginWindow.h"

// POSIX half of LoginWindow (ADR-0251). STUB: on Android sign-in is the app's LoginActivity
// (a WebView, 14.2), which hands the cookies to the engine; the engine never opens a window.
// IsAllowedLoginNavigation stays portable (Private/Auth/LoginPolicy.cpp).

namespace unsignedhx {

Result<CookieJar> RunInteractiveLogin(const LoginOptions&) {
    return MakeError(ErrorCode::InvalidState, "interactive sign-in is done by the platform UI on this platform");
}

Result<void> DeleteLoginProfile(const std::filesystem::path&) {
    return {}; // no engine-owned WebView profile on this platform (Android wipes app_webview/ itself)
}

} // namespace unsignedhx
