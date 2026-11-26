#include "engine/Public/Auth/WebView2Runtime.h"

#include <windows.h>
#include <wrl.h>
#include <WebView2.h>

#include <algorithm>
#include <format>

#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx::WebView2Runtime {

namespace {
    std::string Narrow(const std::wstring_view Wide) {
        if (Wide.empty()) {
            return {};
        }
        const int Size = WideCharToMultiByte(CP_UTF8, 0, Wide.data(), static_cast<int>(Wide.size()), nullptr, 0, nullptr, nullptr);
        std::string Out(static_cast<std::size_t>(Size), '\0');
        WideCharToMultiByte(CP_UTF8, 0, Wide.data(), static_cast<int>(Wide.size()), Out.data(), Size, nullptr, nullptr);
        return Out;
    }
} // namespace

std::optional<Version> ParseVersion(std::wstring_view Text) {
    // A channel suffix ("157.0.4341.46 beta") is informational; only the numbers count. It must
    // be a word, so "157.0.4341.4 6" can't pass as 157.0.4341.4.
    if (const std::size_t Space = Text.find(L' '); Space != std::wstring_view::npos) {
        const std::wstring_view Channel = Text.substr(Space + 1);
        const bool bWord = !Channel.empty() && std::ranges::all_of(Channel, [](const wchar_t C) { return (C >= L'a' && C <= L'z') || (C >= L'A' && C <= L'Z'); });
        if (!bWord) {
            return std::nullopt;
        }
        Text = Text.substr(0, Space);
    }
    Version Out{};
    std::size_t Part = 0;
    std::size_t Digits = 0;
    std::uint64_t Value = 0;
    for (const wchar_t Character : Text) {
        if (Character == L'.') {
            if (Digits == 0 || Part == Out.size() - 1) {
                return std::nullopt;
            }
            Out[Part++] = static_cast<std::uint32_t>(Value);
            Value = 0;
            Digits = 0;
            continue;
        }
        if (Character < L'0' || Character > L'9' || ++Digits > 10) {
            return std::nullopt;
        }
        Value = Value * 10 + static_cast<std::uint64_t>(Character - L'0');
        if (Value > 0xFFFF'FFFFull) {
            return std::nullopt;
        }
    }
    if (Digits == 0 || Part != Out.size() - 1) {
        return std::nullopt;
    }
    Out[Part] = static_cast<std::uint32_t>(Value);
    return Out;
}

std::optional<int> CompareVersions(const std::wstring_view Left, const std::wstring_view Right) {
    const std::optional<Version> A = ParseVersion(Left);
    const std::optional<Version> B = ParseVersion(Right);
    if (!A || !B) {
        return std::nullopt;
    }
    for (std::size_t Index = 0; Index < A->size(); ++Index) {
        if ((*A)[Index] != (*B)[Index]) {
            return (*A)[Index] < (*B)[Index] ? -1 : 1;
        }
    }
    return 0;
}

bool IsSupportedVersion(const std::wstring_view Installed) {
    const std::optional<int> Order = CompareVersions(Installed, MinimumVersion);
    return Order && *Order >= 0;
}

Result<std::string> CheckInstalled() {
    // nullptr folder: the Evergreen runtime. HardenProcess already removed the
    // WEBVIEW2_BROWSER_EXECUTABLE_FOLDER override, so this is the machine's real runtime.
    LPWSTR Raw = nullptr;
    const HRESULT Found = GetAvailableCoreWebView2BrowserVersionString(nullptr, &Raw);
    const std::wstring Installed = Raw ? Raw : L"";
    CoTaskMemFree(Raw);
    if (FAILED(Found) || Installed.empty()) {
        YTM_LOG(LogFallback, Warning, "No WebView2 runtime found (0x{:08x})", static_cast<unsigned>(Found));
        return MakeError(ErrorCode::WebViewOutdated, std::format("the Microsoft Edge WebView2 runtime is not installed (version {} or newer is required)",
                                                                 Narrow(MinimumVersion)));
    }
    // Belt and braces: our parser and the loader's comparison must both say "new enough".
    int LoaderOrder = -1;
    const bool bLoaderAgrees = SUCCEEDED(CompareBrowserVersions(Installed.c_str(), std::wstring(MinimumVersion).c_str(), &LoaderOrder)) && LoaderOrder >= 0;
    if (!IsSupportedVersion(Installed) || !bLoaderAgrees) {
        YTM_LOG(LogFallback, Warning, "WebView2 runtime {} is older than the required {}; refusing to start it", Narrow(Installed), Narrow(MinimumVersion));
        return MakeError(ErrorCode::WebViewOutdated, std::format("the Microsoft Edge WebView2 runtime {} is out of date; update it to {} or newer",
                                                                 Narrow(Installed), Narrow(MinimumVersion)));
    }
    return Narrow(Installed);
}

} // namespace unsignedhx::WebView2Runtime
