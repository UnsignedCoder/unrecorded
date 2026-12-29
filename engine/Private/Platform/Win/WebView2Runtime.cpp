#include "engine/Public/Platform/Win/WebView2Runtime.h"

#include <windows.h>
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <wrl.h>
#include <WebView2.h>

#pragma comment(lib, "wintrust.lib")
#pragma comment(lib, "crypt32.lib")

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

std::filesystem::path FixedRuntimeFolder() {
    wchar_t Buffer[MAX_PATH * 2];
    const DWORD Length = GetModuleFileNameW(nullptr, Buffer, static_cast<DWORD>(std::size(Buffer)));
    if (Length == 0 || Length >= std::size(Buffer)) {
        return {};
    }
    return std::filesystem::path(std::wstring(Buffer, Length)).parent_path() / L"WebView2Runtime";
}

bool IsMicrosoftSigned(const std::filesystem::path& File) {
    WINTRUST_FILE_INFO FileInfo{sizeof(WINTRUST_FILE_INFO)};
    FileInfo.pcwszFilePath = File.c_str();
    WINTRUST_DATA Trust{sizeof(WINTRUST_DATA)};
    Trust.dwUIChoice = WTD_UI_NONE;
    Trust.fdwRevocationChecks = WTD_REVOKE_NONE; // offline-safe; the chain and signature are still verified
    Trust.dwUnionChoice = WTD_CHOICE_FILE;
    Trust.pFile = &FileInfo;
    Trust.dwStateAction = WTD_STATEACTION_VERIFY;
    Trust.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
    GUID Action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG Verdict = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &Action, &Trust);
    bool bMicrosoft = false;
    if (Verdict == ERROR_SUCCESS) {
        // A valid signature from anyone is not enough: the signer must be Microsoft.
        if (CRYPT_PROVIDER_DATA* Provider = WTHelperProvDataFromStateData(Trust.hWVTStateData)) {
            if (CRYPT_PROVIDER_SGNR* Signer = WTHelperGetProvSignerFromChain(Provider, 0, FALSE, 0); Signer && Signer->csCertChain > 0) {
                if (CRYPT_PROVIDER_CERT* Leaf = WTHelperGetProvCertFromChain(Signer, 0); Leaf && Leaf->pCert) {
                    wchar_t Name[256] = {};
                    CertGetNameStringW(Leaf->pCert, CERT_NAME_ATTR_TYPE, 0, const_cast<char*>(szOID_ORGANIZATION_NAME), Name, static_cast<DWORD>(std::size(Name)));
                    bMicrosoft = std::wstring_view(Name) == L"Microsoft Corporation";
                }
            }
        }
    }
    Trust.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &Action, &Trust);
    return bMicrosoft;
}

namespace {
    /** Version of the runtime in Folder (nullptr = Evergreen), or empty if there is none. */
    std::wstring QueryVersion(const wchar_t* Folder, HRESULT& Status) {
        LPWSTR Raw = nullptr;
        Status = GetAvailableCoreWebView2BrowserVersionString(Folder, &Raw);
        std::wstring Out = Raw ? Raw : L"";
        CoTaskMemFree(Raw);
        return SUCCEEDED(Status) ? Out : std::wstring();
    }

    /** Our parser and the loader's comparison must both say "new enough" (belt and braces). */
    bool IsNewEnough(const std::wstring& Installed) {
        int LoaderOrder = -1;
        const bool bLoaderAgrees = SUCCEEDED(CompareBrowserVersions(Installed.c_str(), std::wstring(MinimumVersion).c_str(), &LoaderOrder)) && LoaderOrder >= 0;
        return IsSupportedVersion(Installed) && bLoaderAgrees;
    }
} // namespace

Result<Installation> CheckInstalled() {
    // 1. An app-local Fixed Version runtime, shipped with the app (Program Files ACLs in an
    //    install). Used only if Microsoft-signed and new enough.
    const std::filesystem::path Fixed = FixedRuntimeFolder();
    std::error_code Ec;
    if (!Fixed.empty() && std::filesystem::exists(Fixed / L"msedgewebview2.exe", Ec)) {
        HRESULT Status = S_OK;
        const std::wstring FixedVersion = QueryVersion(Fixed.c_str(), Status);
        if (!IsMicrosoftSigned(Fixed / L"msedgewebview2.exe")) {
            YTM_LOG(LogFallback, Warning, "Ignoring the app-local WebView2 runtime: msedgewebview2.exe is not signed by Microsoft");
        } else if (FixedVersion.empty() || !IsNewEnough(FixedVersion)) {
            YTM_LOG(LogFallback, Warning, "Ignoring the app-local WebView2 runtime {}: {} or newer is required",
                    FixedVersion.empty() ? std::string("(unreadable)") : Narrow(FixedVersion), Narrow(MinimumVersion));
        } else {
            YTM_LOG(LogFallback, Debug, "Using the app-local WebView2 runtime {}", Narrow(FixedVersion));
            return Installation{Narrow(FixedVersion), Fixed};
        }
    }

    // 2. The system (Evergreen) runtime. HardenProcess already removed the
    //    WEBVIEW2_BROWSER_EXECUTABLE_FOLDER override, so this is the machine's real runtime.
    HRESULT Found = S_OK;
    const std::wstring Installed = QueryVersion(nullptr, Found);
    if (Installed.empty()) {
        YTM_LOG(LogFallback, Warning, "No WebView2 runtime found (0x{:08x})", static_cast<unsigned>(Found));
        return MakeError(ErrorCode::WebViewOutdated, std::format("the Microsoft Edge WebView2 runtime is not installed (version {} or newer is required)",
                                                                 Narrow(MinimumVersion)));
    }
    if (!IsNewEnough(Installed)) {
        YTM_LOG(LogFallback, Warning, "WebView2 runtime {} is older than the required {}; refusing to start it", Narrow(Installed), Narrow(MinimumVersion));
        return MakeError(ErrorCode::WebViewOutdated, std::format("the Microsoft Edge WebView2 runtime {} is out of date; update it to {} or newer",
                                                                 Narrow(Installed), Narrow(MinimumVersion)));
    }
    return Installation{Narrow(Installed), {}};
}

} // namespace unsignedhx::WebView2Runtime
