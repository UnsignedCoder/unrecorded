// Windows half of SystemProxy (ADR-0251): the user's WinINet/IE proxy setting (what Windows
// Settings > Proxy writes) and its bypass list, read once per process. A PAC script
// (lpszAutoConfigUrl) is not evaluated: see ADR-0238.

#include "engine/Public/Net/SystemProxy.h"

#include <mutex>

#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Net/HttpClient.h"

#include <windows.h>
#include <winhttp.h>

namespace unsignedhx::SystemProxy {

namespace {
    /** Keeps the ASCII characters of a wide string (proxy settings are host names and ports). */
    std::string AsciiOnly(const wchar_t* Text) {
        std::string Out;
        for (; Text && *Text; ++Text) {
            if (*Text < 0x80) {
                Out += static_cast<char>(*Text);
            }
        }
        return Out;
    }

    Setting ReadWinInet() {
        WINHTTP_CURRENT_USER_IE_PROXY_CONFIG Config{};
        Setting Result;
        if (!WinHttpGetIEProxyConfigForCurrentUser(&Config)) {
            return Result;
        }
        if (Config.lpszProxy) {
            // Format is "host:port" or "http=host:port;https=host:port".
            std::wstring Proxy(Config.lpszProxy);
            if (const size_t Https = Proxy.find(L"https="); Https != std::wstring::npos) {
                Proxy = Proxy.substr(Https + 6);
                Proxy = Proxy.substr(0, Proxy.find(L';'));
            } else if (Proxy.find(L'=') != std::wstring::npos) {
                Proxy.clear(); // only per-scheme entries for schemes we don't use
            }
            Result.Proxy = AsciiOnly(Proxy.c_str());
        }
        if (!Result.Proxy.empty()) {
            Result.NoProxy = HttpClient::ProxyBypassToNoProxy(AsciiOnly(Config.lpszProxyBypass));
            YTM_LOG(LogNet, Info, "Using system proxy {} (bypass: {})", Result.Proxy, Result.NoProxy.empty() ? "none" : Result.NoProxy);
        }
        if (Config.lpszAutoConfigUrl) { GlobalFree(Config.lpszAutoConfigUrl); }
        if (Config.lpszProxy) { GlobalFree(Config.lpszProxy); }
        if (Config.lpszProxyBypass) { GlobalFree(Config.lpszProxyBypass); }
        return Result;
    }
} // namespace

Setting Current() {
    static const Setting Cached = ReadWinInet();
    return Cached;
}

} // namespace unsignedhx::SystemProxy
