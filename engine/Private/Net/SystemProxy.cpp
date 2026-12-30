// The portable half of SystemProxy: the host proxy store and its conversion to curl's terms.
// Current() lives in the platform files (Private/Platform/{Win,Posix}/SystemProxy.cpp).

#include "engine/Public/Net/SystemProxy.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <mutex>

#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Net/HttpClient.h"

namespace unsignedhx::SystemProxy {

namespace {
    std::mutex HostMutex;
    Setting HostValue;
    /** The last host setting was PAC-only (logged once, not per network change). */
    bool bHostPacOnly = false;

    bool IsHostChar(const char C) {
        return std::isalnum(static_cast<unsigned char>(C)) || C == '.' || C == '-' || C == '_' || C == ':';
    }
} // namespace

Setting FromHost(const HostProxy& Proxy) {
    if (Proxy.bPacOnly || Proxy.Host.empty() || Proxy.Port < 1 || Proxy.Port > 65535) {
        return {};
    }
    std::string_view Host = Proxy.Host;
    if (Host.size() > 2 && Host.front() == '[' && Host.back() == ']') {
        Host = Host.substr(1, Host.size() - 2);
    }
    // Only a bare host name or address: no scheme, credentials, path or spaces reach curl.
    if (Host.empty() || !std::ranges::all_of(Host, IsHostChar)) {
        return {};
    }
    Setting Out;
    Out.Proxy = Host.find(':') != std::string_view::npos ? std::format("[{}]:{}", Host, Proxy.Port) : std::format("{}:{}", Host, Proxy.Port);
    // Android's exclusion patterns ("*.example.com", "localhost", "10.*") are WinINet's bypass
    // forms without "<local>", so the same conversion applies.
    std::string Bypass;
    for (const std::string& Exclusion : Proxy.Exclusions) {
        Bypass += Exclusion;
        Bypass += ';';
    }
    Out.NoProxy = HttpClient::ProxyBypassToNoProxy(Bypass);
    return Out;
}

void SetHost(const std::optional<HostProxy>& Proxy) {
    Setting Next = Proxy ? FromHost(*Proxy) : Setting{};
    const bool bPacOnly = Proxy && Proxy->bPacOnly;
    std::scoped_lock Lock(HostMutex);
    if (Next == HostValue && bPacOnly == bHostPacOnly) {
        return;
    }
    bHostPacOnly = bPacOnly;
    if (bPacOnly) {
        YTM_LOG(LogNet, Info, "The network sets a PAC proxy script; it is not evaluated, connecting directly");
    } else if (Next.Proxy.empty()) {
        YTM_LOG(LogNet, Info, "No proxy: connecting directly");
    } else {
        YTM_LOG(LogNet, Info, "Using the network's proxy {} (bypass: {})", Next.Proxy, Next.NoProxy.empty() ? "none" : Next.NoProxy);
    }
    HostValue = std::move(Next);
}

Setting Detail::HostSetting() {
    std::scoped_lock Lock(HostMutex);
    return HostValue;
}

} // namespace unsignedhx::SystemProxy
