#include "engine/Public/Auth/LoginWindow.h"

#include <regex>
#include <string>

#include "engine/Private/Core/UrlHost.h"

// The sign-in navigation allowlist, portable so every platform's login WebView (WebView2 on
// Windows, the Android LoginActivity through JNI) enforces the same hosts (ADR-0251).

namespace unsignedhx {

bool IsAllowedLoginNavigation(const std::string_view Url) {
    if (Url == "about:blank") {
        return true;
    }
    const std::string Host = UrlHost::HttpsHost(Url);
    if (Host.empty()) {
        return false;
    }
    if (UrlHost::IsOrSubdomainOf(Host, "google.com") || UrlHost::IsOrSubdomainOf(Host, "youtube.com")) {
        return true;
    }
    // After sign-in Google sets the session on the user's country domain too
    // (accounts.google.com.ng, accounts.google.de, www.google.co.uk). Exactly `accounts.` or
    // `www.` + `google.` + one country label, optionally after `com.`/`co.`; nothing else.
    static const std::regex CountryGoogle(R"(^(accounts|www)\.google\.(com?\.)?[a-z]{2}$)");
    return std::regex_match(Host, CountryGoogle);
}

} // namespace unsignedhx
