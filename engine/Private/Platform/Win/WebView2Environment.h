#pragma once
#include <wrl.h>
#include <WebView2.h>
#include <WebView2EnvironmentOptions.h>

namespace unsignedhx::WebView2Shared {
    /**
     * @brief Environment options used by every WebView2 the engine creates (3.8.4).
     *
     * The login window and the fallback player share one profile folder, so the fallback
     * plays with the session the user signed in with. WebView2 refuses to open the same
     * profile twice with different options, so both must come from here.
     *
     * Autoplay without a gesture: the fallback window is never clicked, so the page could
     * not start audio otherwise. Nothing else is relaxed.
     */
    inline Microsoft::WRL::ComPtr<ICoreWebView2EnvironmentOptions> MakeOptions() {
        auto Options = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
        Options->put_AdditionalBrowserArguments(L"--autoplay-policy=no-user-gesture-required");
        return Options;
    }
} // namespace unsignedhx::WebView2Shared
