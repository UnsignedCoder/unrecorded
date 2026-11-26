#include "engine/Public/Auth/LoginWindow.h"

#include <windows.h>
#include <wrl.h>
#include <WebView2.h>

#include <format>
#include <string>

#include "engine/Private/Platform/Win/WebView2Environment.h"
#include "engine/Public/Auth/WebView2Runtime.h"
#include "engine/Public/Core/LogCategories.h"

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace unsignedhx {

namespace {
    std::string Narrow(const std::wstring_view Wide) {
        if (Wide.empty()) {
            return {};
        }
        const int Size = WideCharToMultiByte(CP_UTF8, 0, Wide.data(), static_cast<int>(Wide.size()), nullptr, 0, nullptr, nullptr);
        std::string Out(static_cast<size_t>(Size), '\0');
        WideCharToMultiByte(CP_UTF8, 0, Wide.data(), static_cast<int>(Wide.size()), Out.data(), Size, nullptr, nullptr);
        return Out;
    }

    /** Host part of an https URL, lower-cased; empty if not https. */
    std::wstring HttpsHost(const std::wstring_view Url) {
        constexpr std::wstring_view Scheme = L"https://";
        if (Url.size() <= Scheme.size() || _wcsnicmp(Url.data(), Scheme.data(), Scheme.size()) != 0) {
            return {};
        }
        std::wstring_view Rest = Url.substr(Scheme.size());
        Rest = Rest.substr(0, Rest.find_first_of(L"/?#"));
        if (Rest.find(L'@') != std::wstring_view::npos) {
            return {}; // userinfo tricks (https://google.com@evil.example) are never legitimate here
        }
        Rest = Rest.substr(0, Rest.find(L':')); // strip port
        std::wstring Host(Rest);
        for (wchar_t& Character : Host) {
            Character = static_cast<wchar_t>(towlower(Character));
        }
        return Host;
    }

    bool HostIsOrEndsWith(const std::wstring& Host, const std::wstring_view Root) {
        return Host == Root || (Host.size() > Root.size() && Host.ends_with(Root) && Host[Host.size() - Root.size() - 1] == L'.');
    }

    /** State shared between the window procedure and the WebView2 callbacks. */
    struct LoginState {
        HWND Window = nullptr;
        ComPtr<ICoreWebView2Controller> Controller;
        ComPtr<ICoreWebView2> WebView;
        CookieJar Captured;
        bool bDone = false;
        bool bSucceeded = false;
        HRESULT FailureCode = S_OK;
    };

    LRESULT CALLBACK LoginWndProc(HWND Window, UINT Message, WPARAM WParam, LPARAM LParam) {
        auto* State = reinterpret_cast<LoginState*>(GetWindowLongPtrW(Window, GWLP_USERDATA));
        switch (Message) {
            case WM_SIZE:
                if (State && State->Controller) {
                    RECT Bounds;
                    GetClientRect(Window, &Bounds);
                    State->Controller->put_Bounds(Bounds);
                }
                return 0;
            case WM_CLOSE:
                if (State) {
                    State->bDone = true;
                }
                DestroyWindow(Window);
                return 0;
            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;
            default:
                return DefWindowProcW(Window, Message, WParam, LParam);
        }
    }

    /** Reads every cookie applicable to music.youtube.com and finishes if a signed-in session exists. */
    void TryCaptureCookies(LoginState* State) {
        ComPtr<ICoreWebView2_2> WebView2;
        if (FAILED(State->WebView.As(&WebView2))) {
            return;
        }
        ComPtr<ICoreWebView2CookieManager> CookieManager;
        if (FAILED(WebView2->get_CookieManager(&CookieManager))) {
            return;
        }
        CookieManager->GetCookies(L"https://music.youtube.com",
            Callback<ICoreWebView2GetCookiesCompletedHandler>([State](HRESULT Result, ICoreWebView2CookieList* List) -> HRESULT {
                if (FAILED(Result) || !List) {
                    return S_OK;
                }
                CookieJar Jar;
                UINT Count = 0;
                List->get_Count(&Count);
                for (UINT Index = 0; Index < Count; ++Index) {
                    ComPtr<ICoreWebView2Cookie> Cookie;
                    if (FAILED(List->GetValueAtIndex(Index, &Cookie))) {
                        continue;
                    }
                    LPWSTR Name = nullptr;
                    LPWSTR Value = nullptr;
                    LPWSTR Domain = nullptr;
                    Cookie->get_Name(&Name);
                    Cookie->get_Value(&Value);
                    Cookie->get_Domain(&Domain);
                    if (Name && Value && Domain && CookieJar::IsAllowedDomain(Narrow(Domain))) {
                        Jar.Set(Narrow(Name), Narrow(Value));
                    }
                    CoTaskMemFree(Name);
                    CoTaskMemFree(Value);
                    CoTaskMemFree(Domain);
                }
                if (Jar.HasSignedInSession()) {
                    YTM_LOG(LogAuth, Info, "Sign-in complete: captured {} session cookies", Jar.Size());
                    State->Captured = std::move(Jar);
                    State->bSucceeded = true;
                    PostMessageW(State->Window, WM_CLOSE, 0, 0);
                }
                return S_OK;
            }).Get());
    }
} // namespace

bool IsAllowedLoginNavigation(const std::wstring_view Url) {
    if (Url == L"about:blank") {
        return true;
    }
    const std::wstring Host = HttpsHost(Url);
    return !Host.empty() && (HostIsOrEndsWith(Host, L"google.com") || HostIsOrEndsWith(Host, L"youtube.com"));
}

void DeleteLoginProfile(const std::filesystem::path& ProfileDirectory) {
    std::error_code Ec;
    std::filesystem::remove_all(ProfileDirectory, Ec);
    if (Ec) {
        YTM_LOG(LogAuth, Warning, "Could not delete the login profile: {}", Ec.message());
    }
}

Result<CookieJar> RunInteractiveLogin(const LoginOptions& Options) {
    // The user types their Google password into this runtime: never into one with a known
    // exploited bug (ADR-0022). The UI turns WebViewOutdated into "update Edge WebView2".
    if (Result<std::string> Runtime = WebView2Runtime::CheckInstalled(); !Runtime) {
        return std::unexpected(Runtime.error());
    }
    const HRESULT ComInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool bUninitCom = SUCCEEDED(ComInit);
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    LoginState State;
    const HINSTANCE Instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW Class{sizeof(WNDCLASSEXW)};
    Class.lpfnWndProc = &LoginWndProc;
    Class.hInstance = Instance;
    Class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    Class.hbrBackground = CreateSolidBrush(RGB(15, 15, 15));
    Class.lpszClassName = L"UnrecordedLoginWindow";
    RegisterClassExW(&Class);

    const UINT Dpi = GetDpiForSystem();
    State.Window = CreateWindowExW(0, Class.lpszClassName, Options.Title.c_str(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                                   MulDiv(520, static_cast<int>(Dpi), 96), MulDiv(720, static_cast<int>(Dpi), 96), nullptr, nullptr, Instance, nullptr);
    if (!State.Window) {
        if (bUninitCom) { CoUninitialize(); }
        return MakeError(ErrorCode::Unknown, "could not create the sign-in window");
    }
    SetWindowLongPtrW(State.Window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&State));
    ShowWindow(State.Window, SW_SHOW);

    std::error_code Ec;
    std::filesystem::create_directories(Options.ProfileDirectory, Ec);

    const auto EnvOptions = WebView2Shared::MakeOptions(); // same profile + options as the fallback player (3.8.4)
    const HRESULT EnvResult = CreateCoreWebView2EnvironmentWithOptions(nullptr, Options.ProfileDirectory.c_str(), EnvOptions.Get(),
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([&State](HRESULT Result, ICoreWebView2Environment* Environment) -> HRESULT {
            if (FAILED(Result) || !Environment) {
                State.FailureCode = Result;
                PostMessageW(State.Window, WM_CLOSE, 0, 0);
                return S_OK;
            }
            return Environment->CreateCoreWebView2Controller(State.Window,
                Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>([&State](HRESULT Result, ICoreWebView2Controller* Controller) -> HRESULT {
                    if (FAILED(Result) || !Controller) {
                        State.FailureCode = Result;
                        PostMessageW(State.Window, WM_CLOSE, 0, 0);
                        return S_OK;
                    }
                    State.Controller = Controller;
                    State.Controller->get_CoreWebView2(&State.WebView);

                    ComPtr<ICoreWebView2Settings> Settings;
                    State.WebView->get_Settings(&Settings);
                    Settings->put_AreDevToolsEnabled(FALSE);
                    Settings->put_AreHostObjectsAllowed(FALSE);
                    Settings->put_IsWebMessageEnabled(FALSE);
                    Settings->put_IsStatusBarEnabled(FALSE);
                    Settings->put_IsZoomControlEnabled(TRUE);

                    // Top-level navigation allowlist. Sub-resources (gstatic and so on) aren't top-level.
                    State.WebView->add_NavigationStarting(
                        Callback<ICoreWebView2NavigationStartingEventHandler>([](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* Args) -> HRESULT {
                            LPWSTR Uri = nullptr;
                            Args->get_Uri(&Uri);
                            const std::wstring Url = Uri ? Uri : L"";
                            CoTaskMemFree(Uri);
                            if (!IsAllowedLoginNavigation(Url)) {
                                Args->put_Cancel(TRUE);
                                YTM_LOG(LogAuth, Warning, "Blocked sign-in navigation to host '{}'", Narrow(HttpsHost(Url)));
                            }
                            return S_OK;
                        }).Get(), nullptr);

                    // No popups: Google's sign-in flow doesn't need them.
                    State.WebView->add_NewWindowRequested(
                        Callback<ICoreWebView2NewWindowRequestedEventHandler>([](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* Args) -> HRESULT {
                            Args->put_Handled(TRUE);
                            return S_OK;
                        }).Get(), nullptr);

                    // Once YouTube Music itself has loaded, the session cookies exist.
                    State.WebView->add_NavigationCompleted(
                        Callback<ICoreWebView2NavigationCompletedEventHandler>([&State](ICoreWebView2* Sender, ICoreWebView2NavigationCompletedEventArgs* Args) -> HRESULT {
                            BOOL bSuccess = FALSE;
                            Args->get_IsSuccess(&bSuccess);
                            LPWSTR Uri = nullptr;
                            Sender->get_Source(&Uri);
                            const std::wstring Url = Uri ? Uri : L"";
                            CoTaskMemFree(Uri);
                            if (bSuccess && HttpsHost(Url) == L"music.youtube.com") {
                                TryCaptureCookies(&State);
                            }
                            return S_OK;
                        }).Get(), nullptr);

                    RECT Bounds;
                    GetClientRect(State.Window, &Bounds);
                    State.Controller->put_Bounds(Bounds);
                    State.WebView->Navigate(L"https://accounts.google.com/ServiceLogin?service=youtube&passive=true&continue=https%3A%2F%2Fmusic.youtube.com%2F");
                    return S_OK;
                }).Get());
        }).Get());

    if (FAILED(EnvResult)) {
        DestroyWindow(State.Window);
        if (bUninitCom) { CoUninitialize(); }
        return MakeError(ErrorCode::Unknown, std::format("WebView2 runtime unavailable (0x{:08x}); install the Evergreen runtime or use cookie import",
                                                         static_cast<unsigned>(EnvResult)));
    }

    MSG Msg;
    while (GetMessageW(&Msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&Msg);
        DispatchMessageW(&Msg);
    }

    if (State.Controller) {
        State.Controller->Close();
    }
    State.WebView.Reset();
    State.Controller.Reset();
    UnregisterClassW(Class.lpszClassName, Instance);
    if (bUninitCom) {
        CoUninitialize();
    }

    if (State.bSucceeded) {
        return std::move(State.Captured);
    }
    if (FAILED(State.FailureCode)) {
        return MakeError(ErrorCode::Unknown, std::format("WebView2 failed to start (0x{:08x})", static_cast<unsigned>(State.FailureCode)));
    }
    return MakeError(ErrorCode::Cancelled, "sign-in window closed before a session was captured");
}

} // namespace unsignedhx
