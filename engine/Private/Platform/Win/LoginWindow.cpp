#include "engine/Public/Auth/LoginWindow.h"

#include <windows.h>
#include <wrl.h>
#include <WebView2.h>

#include <algorithm>
#include <chrono>
#include <format>
#include <regex>
#include <string>
#include <thread>

#include "engine/Private/Platform/Win/WebView2Environment.h"
#include "engine/Public/Auth/WebView2Runtime.h"
#include "engine/Public/Core/FsNoThrow.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/SafeFs.h"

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

    constexpr wchar_t WipeWindowClass[] = L"UnrecordedProfileWipe";
    /** Upper bound for the whole clear + browser-exit wait. */
    constexpr UINT WipeTimeoutMs = 15'000;
    constexpr UINT_PTR WipeTimer = 1;

    /** State of one profile wipe, owned by its STA thread. */
    struct WipeState {
        HWND Window = nullptr;
        ComPtr<ICoreWebView2Environment> Environment;
        ComPtr<ICoreWebView2Controller> Controller;
        EventRegistrationToken ExitToken{};
        bool bExitSubscribed = false;
        bool bCleared = false;
        bool bBrowserExited = false;
        bool bTimedOut = false;
        HRESULT Failure = S_OK;
    };

    LRESULT CALLBACK WipeWndProc(HWND Window, UINT Message, WPARAM WParam, LPARAM LParam) {
        auto* State = reinterpret_cast<WipeState*>(GetWindowLongPtrW(Window, GWLP_USERDATA));
        switch (Message) {
            case WM_TIMER:
                if (State) {
                    State->bTimedOut = true;
                }
                DestroyWindow(Window);
                return 0;
            case WM_DESTROY:
                KillTimer(Window, WipeTimer);
                PostQuitMessage(0);
                return 0;
            default:
                return DefWindowProcW(Window, Message, WParam, LParam);
        }
    }

    /** Ends the wipe's message loop (idempotent). */
    void FinishWipe(WipeState& State) {
        if (State.Window && IsWindow(State.Window)) {
            DestroyWindow(State.Window);
        }
    }

    /** Closes the WebView; the loop then waits for BrowserProcessExited if we could subscribe. */
    void CloseWipeWebView(WipeState& State) {
        if (State.Controller) {
            State.Controller->Close();
            State.Controller.Reset();
        }
        if (!State.bExitSubscribed) {
            FinishWipe(State);
        }
    }

    /**
     * Must run on a thread of its own: initialises COM as STA and pumps messages. Opens a
     * hidden WebView2 on the profile, clears all browsing data, closes it and waits for the
     * browser processes to exit so the folder can be deleted.
     */
    Result<void> ClearProfileBrowsingData(const std::filesystem::path& ProfileDirectory, const std::filesystem::path& BrowserFolder) {
        const HRESULT ComInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        WipeState State;
        const HINSTANCE Instance = GetModuleHandleW(nullptr);
        WNDCLASSEXW Class{sizeof(WNDCLASSEXW)};
        Class.lpfnWndProc = &WipeWndProc;
        Class.hInstance = Instance;
        Class.lpszClassName = WipeWindowClass;
        RegisterClassExW(&Class);
        // Never shown: a hidden top-level window is a valid WebView2 parent (the fallback uses one).
        State.Window = CreateWindowExW(0, WipeWindowClass, L"", WS_OVERLAPPED, 0, 0, 100, 100, nullptr, nullptr, Instance, nullptr);
        if (!State.Window) {
            UnregisterClassW(WipeWindowClass, Instance);
            if (SUCCEEDED(ComInit)) { CoUninitialize(); }
            return MakeError(ErrorCode::Unknown, "could not create the profile-wipe window");
        }
        SetWindowLongPtrW(State.Window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&State));
        SetTimer(State.Window, WipeTimer, WipeTimeoutMs, nullptr);

        // Same options as the login window and fallback: WebView2 refuses a profile opened with others.
        const auto EnvOptions = WebView2Shared::MakeOptions();
        const HRESULT EnvResult = CreateCoreWebView2EnvironmentWithOptions(BrowserFolder.empty() ? nullptr : BrowserFolder.c_str(), ProfileDirectory.c_str(), EnvOptions.Get(),
            Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([&State](HRESULT Result, ICoreWebView2Environment* Environment) -> HRESULT {
                if (FAILED(Result) || !Environment) {
                    State.Failure = FAILED(Result) ? Result : E_FAIL;
                    FinishWipe(State);
                    return S_OK;
                }
                State.Environment = Environment;
                if (ComPtr<ICoreWebView2Environment5> Environment5; SUCCEEDED(State.Environment.As(&Environment5))) {
                    State.bExitSubscribed = SUCCEEDED(Environment5->add_BrowserProcessExited(
                        Callback<ICoreWebView2BrowserProcessExitedEventHandler>([&State](ICoreWebView2Environment*, ICoreWebView2BrowserProcessExitedEventArgs*) -> HRESULT {
                            State.bBrowserExited = true;
                            FinishWipe(State);
                            return S_OK;
                        }).Get(),
                        &State.ExitToken));
                }
                return Environment->CreateCoreWebView2Controller(State.Window,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>([&State](HRESULT Result, ICoreWebView2Controller* Controller) -> HRESULT {
                        if (FAILED(Result) || !Controller) {
                            State.Failure = FAILED(Result) ? Result : E_FAIL;
                            // No WebView exists, so the browser may never report an exit: don't wait for it.
                            State.bExitSubscribed = false;
                            FinishWipe(State);
                            return S_OK;
                        }
                        State.Controller = Controller;
                        ComPtr<ICoreWebView2> WebView;
                        ComPtr<ICoreWebView2_13> WebView13;
                        ComPtr<ICoreWebView2Profile> Profile;
                        ComPtr<ICoreWebView2Profile2> Profile2;
                        if (FAILED(Controller->get_CoreWebView2(&WebView)) || FAILED(WebView.As(&WebView13)) || FAILED(WebView13->get_Profile(&Profile)) ||
                            FAILED(Profile.As(&Profile2))) {
                            State.Failure = E_NOINTERFACE;
                            CloseWipeWebView(State);
                            return S_OK;
                        }
                        const HRESULT Started = Profile2->ClearBrowsingDataAll(
                            Callback<ICoreWebView2ClearBrowsingDataCompletedHandler>([&State](HRESULT Cleared) -> HRESULT {
                                State.bCleared = SUCCEEDED(Cleared);
                                State.Failure = Cleared;
                                CloseWipeWebView(State);
                                return S_OK;
                            }).Get());
                        if (FAILED(Started)) {
                            State.Failure = Started;
                            CloseWipeWebView(State);
                        }
                        return S_OK;
                    }).Get());
            }).Get());
        if (FAILED(EnvResult)) {
            State.Failure = EnvResult;
            FinishWipe(State);
        }

        MSG Msg;
        while (GetMessageW(&Msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&Msg);
            DispatchMessageW(&Msg);
        }

        if (State.Controller) {
            State.Controller->Close();
            State.Controller.Reset();
        }
        if (State.bExitSubscribed) {
            if (ComPtr<ICoreWebView2Environment5> Environment5; SUCCEEDED(State.Environment.As(&Environment5))) {
                Environment5->remove_BrowserProcessExited(State.ExitToken);
            }
        }
        State.Environment.Reset();
        UnregisterClassW(WipeWindowClass, Instance);
        if (SUCCEEDED(ComInit)) {
            CoUninitialize();
        }

        if (State.bTimedOut) {
            YTM_LOG(LogAuth, Warning, "WebView2 profile wipe timed out (cleared: {}, browser exited: {})", State.bCleared, State.bBrowserExited);
        }
        if (!State.bCleared) {
            return MakeError(ErrorCode::Unknown, std::format("ClearBrowsingDataAll failed (0x{:08x})", static_cast<unsigned>(State.Failure)));
        }
        return {};
    }
} // namespace

bool IsAllowedLoginNavigation(const std::wstring_view Url) {
    if (Url == L"about:blank") {
        return true;
    }
    const std::wstring Host = HttpsHost(Url);
    if (Host.empty()) {
        return false;
    }
    if (HostIsOrEndsWith(Host, L"google.com") || HostIsOrEndsWith(Host, L"youtube.com")) {
        return true;
    }
    // After sign-in Google sets the session on the user's country domain too
    // (accounts.google.com.ng, accounts.google.de, www.google.co.uk). Exactly `accounts.` or
    // `www.` + `google.` + one country label, optionally after `com.`/`co.`; nothing else.
    static const std::wregex CountryGoogle(LR"(^(accounts|www)\.google\.(com?\.)?[a-z]{2}$)");
    return std::regex_match(Host, CountryGoogle);
}

Result<void> RemoveProfileDirectory(const std::filesystem::path& Directory, const int Attempts, const std::chrono::milliseconds Delay) {
    Result<void> Removed;
    for (int Attempt = 1; Attempt <= std::max(1, Attempts); ++Attempt) {
        // Never descends through a junction or symlink inside the profile (M0-10).
        Removed = SafeFs::RemoveTree(Directory);
        // Gone means gone by name (a dangling link still counts as present).
        if (GetFileAttributesW(Directory.c_str()) == INVALID_FILE_ATTRIBUTES && (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND)) {
            return {};
        }
        if (Attempt < Attempts) {
            std::this_thread::sleep_for(Delay);
        }
    }
    return MakeError(ErrorCode::IoError, std::format("could not delete {} ({})", FsNoThrow::ToUtf8(Directory.filename()), Removed ? "still present" : Removed.error().Message));
}

Result<void> DeleteLoginProfile(const std::filesystem::path& ProfileDirectory) {
    std::error_code Ec;
    if (!std::filesystem::exists(ProfileDirectory, Ec)) {
        return {};
    }
    if (Result<WebView2Runtime::Installation> Runtime = WebView2Runtime::CheckInstalled(); Runtime) {
        // COM must be STA with a message loop for WebView2; the caller's thread may be MTA.
        Result<void> Cleared = MakeError(ErrorCode::Unknown, "not run");
        std::thread([&] { Cleared = ClearProfileBrowsingData(ProfileDirectory, Runtime->BrowserFolder); }).join();
        if (!Cleared) {
            YTM_LOG(LogAuth, Warning, "Could not clear the WebView2 profile before deleting it: {}", Cleared.error().ToString());
        }
    } else {
        YTM_LOG(LogAuth, Warning, "Skipping the WebView2 browsing-data clear ({}); deleting the profile folder only", Runtime.error().ToString());
    }
    if (Result<void> Removed = RemoveProfileDirectory(ProfileDirectory); !Removed) {
        YTM_LOG(LogAuth, Warning, "The WebView2 profile is still on disk after sign-out: {}", Removed.error().ToString());
        return Removed;
    }
    YTM_LOG(LogAuth, Info, "WebView2 profile wiped");
    return {};
}

Result<CookieJar> RunInteractiveLogin(const LoginOptions& Options) {
    // The user types their Google password into this runtime: never into one with a known
    // exploited bug (ADR-0022). The UI turns WebViewOutdated into "update Edge WebView2".
    Result<WebView2Runtime::Installation> Runtime = WebView2Runtime::CheckInstalled();
    if (!Runtime) {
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
    // Sign-out while the window is open closes it (the result is then Cancelled), so the
    // profile can be wiped. Runs at once if stop was already requested.
    const std::stop_callback CloseOnStop(Options.StopToken, [Window = State.Window] { PostMessageW(Window, WM_CLOSE, 0, 0); });
    ShowWindow(State.Window, SW_SHOW);

    std::error_code Ec;
    std::filesystem::create_directories(Options.ProfileDirectory, Ec);

    const auto EnvOptions = WebView2Shared::MakeOptions(); // same profile + options as the fallback player (3.8.4)
    const HRESULT EnvResult = CreateCoreWebView2EnvironmentWithOptions(Runtime->FolderArgument(), Options.ProfileDirectory.c_str(), EnvOptions.Get(),
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([&State, &Options](HRESULT Result, ICoreWebView2Environment* Environment) -> HRESULT {
            if (FAILED(Result) || !Environment) {
                State.FailureCode = Result;
                PostMessageW(State.Window, WM_CLOSE, 0, 0);
                return S_OK;
            }
            return Environment->CreateCoreWebView2Controller(State.Window,
                Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>([&State, &Options](HRESULT Result, ICoreWebView2Controller* Controller) -> HRESULT {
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
                    State.WebView->Navigate(Options.bAddAccount
                                                ? L"https://accounts.google.com/AddSession?service=youtube&continue=https%3A%2F%2Fmusic.youtube.com%2F"
                                                : L"https://accounts.google.com/ServiceLogin?service=youtube&passive=true&continue=https%3A%2F%2Fmusic.youtube.com%2F");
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
