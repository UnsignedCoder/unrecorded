#include "engine/Public/Playback/FallbackBackend.h"

#include <windows.h>

#include <condition_variable>
#include <ctime>
#include <deque>
#include <format>
#include <functional>
#include <mutex>
#include <regex>
#include <set>
#include <thread>

#include "engine/Private/Platform/Win/WebView2Environment.h"
#include "engine/Public/Auth/WebView2Runtime.h"
#include "engine/Public/Core/LogCategories.h"

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace unsignedhx {

namespace {
    constexpr UINT WmRunCommands = WM_APP + 1;
    constexpr wchar_t WindowClassName[] = L"UnrecordedFallbackPlayer";

    std::string Narrow(const std::wstring_view Wide) {
        if (Wide.empty()) {
            return {};
        }
        const int Size = WideCharToMultiByte(CP_UTF8, 0, Wide.data(), static_cast<int>(Wide.size()), nullptr, 0, nullptr, nullptr);
        std::string Out(static_cast<size_t>(Size), '\0');
        WideCharToMultiByte(CP_UTF8, 0, Wide.data(), static_cast<int>(Wide.size()), Out.data(), Size, nullptr, nullptr);
        return Out;
    }

    /** Host of a URL for logs (never the full URL: query strings can carry tokens). */
    std::string HostForLog(const std::wstring_view Url) {
        const std::size_t Start = Url.find(L"://");
        if (Start == std::wstring_view::npos) {
            return Narrow(Url.substr(0, 16));
        }
        const std::wstring_view Rest = Url.substr(Start + 3);
        return Narrow(Rest.substr(0, Rest.find_first_of(L"/?#")));
    }
} // namespace

/** Everything owned by the UI thread, plus the thread-safe state snapshot. */
struct FallbackBackend::Impl {
    FallbackOptions Options;
    std::jthread UiThread;

    // --- Owned by the UI thread ---
    HWND Window = nullptr;
    ComPtr<ICoreWebView2Environment> Environment;
    ComPtr<ICoreWebView2Controller> Controller;
    ComPtr<ICoreWebView2> WebView;
    /** Hosts already logged as blocked (log each once). */
    std::set<std::string> LoggedBlockedHosts;
    /** Watch URL of the current Load (for the consent retry). */
    std::wstring CurrentWatchUrl;
    /** The consent retry happens at most once per Load. */
    bool bConsentRetried = false;

    // --- Shared, guarded by Mutex ---
    std::mutex Mutex;
    std::condition_variable ReadyCv;
    bool bStarted = false;
    bool bReady = false;
    std::optional<Error> StartError;
    std::deque<std::function<void()>> Commands;
    StateCallback OnState;
    std::string LoadedId;
    bool bWantPlaying = false;
    /** First page event after a Load: bring the page in line with Play/Pause/volume. */
    bool bReconcilePending = false;
    float Volume = 1.0f;

    // --- Lock-free snapshot for getters ---
    std::atomic<PlayerState> State{PlayerState::Idle};
    std::atomic<long long> PositionMs{0};
    std::atomic<long long> DurationMs{0};
    std::atomic<bool> bAd{false};

    /** Queues a command for the UI thread. */
    void Post(std::function<void()> Command) {
        HWND Target = nullptr;
        {
            std::scoped_lock Lock(Mutex);
            if (!Window) {
                return;
            }
            Commands.push_back(std::move(Command));
            Target = Window;
        }
        PostMessageW(Target, WmRunCommands, 0, 0);
    }

    /** Sends one fixed-shape command to the controller script. */
    void PostToPage(std::string Json) {
        Post([this, Json = std::move(Json)] {
            if (WebView) {
                WebView->PostWebMessageAsJson(std::wstring(Json.begin(), Json.end()).c_str());
            }
        });
    }

    void SetState(const PlayerState NewState) {
        if (State.exchange(NewState) == NewState) {
            return;
        }
        StateCallback Callback;
        {
            std::scoped_lock Lock(Mutex);
            Callback = OnState;
        }
        YTM_LOG(LogFallback, Debug, "Fallback state: {}", PlayerStateName(NewState));
        if (Callback) {
            Callback(NewState);
        }
    }

    /** UI thread: one validated message from the page. */
    void OnPageMessage(const FallbackProtocol::PageEvent& Event) {
        bool bOtherTrack = false;
        bool bSendPlay = false;
        bool bSendPause = false;
        float VolumeToSend = -1.0f;
        {
            std::scoped_lock Lock(Mutex);
            if (LoadedId.empty()) {
                return;
            }
            bOtherTrack = !Event.VideoId.empty() && Event.VideoId != LoadedId;
            if (!bOtherTrack) {
                PositionMs = Event.Position.count();
                DurationMs = Event.Duration.count();
                bAd = Event.bAd;
                if (bReconcilePending && Event.State != PlayerState::Error) {
                    bReconcilePending = false;
                    VolumeToSend = Volume;
                    bSendPlay = bWantPlaying && Event.State == PlayerState::Paused;
                    bSendPause = !bWantPlaying && (Event.State == PlayerState::Playing || Event.State == PlayerState::Buffering);
                }
            }
        }
        if (bOtherTrack) {
            // YouTube Music moved on to its own next track: ours has ended. Hold the page.
            if (State.load() != PlayerState::Ended) {
                PostToPage(R"({"cmd":"pause"})");
                SetState(PlayerState::Ended);
            }
            return;
        }
        if (VolumeToSend >= 0.0f) {
            // Same cubic curve as the native Player, so the slider sounds the same on both backends.
            PostToPage(std::format(R"({{"cmd":"volume","value":{}}})", VolumeToSend * VolumeToSend * VolumeToSend));
        }
        if (bSendPlay) {
            PostToPage(R"({"cmd":"play"})");
        }
        if (bSendPause) {
            PostToPage(R"({"cmd":"pause"})");
            SetState(PlayerState::Paused);
            return;
        }
        SetState(Event.State);
    }

    bool HasLoadedTrack() {
        std::scoped_lock Lock(Mutex);
        return !LoadedId.empty();
    }

    /** UI thread: blocks a request with a synthetic 403. */
    void BlockRequest(ICoreWebView2WebResourceRequestedEventArgs* Args, const std::wstring& Url) {
        ComPtr<ICoreWebView2WebResourceResponse> Response;
        if (Environment && SUCCEEDED(Environment->CreateWebResourceResponse(nullptr, 403, L"Blocked", L"", &Response))) {
            Args->put_Response(Response.Get());
        }
        if (const std::string Host = HostForLog(Url); LoggedBlockedHosts.insert(Host).second) {
            YTM_LOG(LogFallback, Info, "Fallback blocked requests to '{}'", Host);
        }
    }

    /** UI thread: configures the WebView once the controller exists. */
    void ConfigureWebView() {
        ComPtr<ICoreWebView2Settings> Settings;
        WebView->get_Settings(&Settings);
        Settings->put_AreDevToolsEnabled(FALSE);
        Settings->put_AreHostObjectsAllowed(FALSE);
        Settings->put_IsWebMessageEnabled(TRUE); // the controller script's only channel
        Settings->put_IsStatusBarEnabled(FALSE);
        Settings->put_AreDefaultContextMenusEnabled(FALSE);
        Settings->put_AreDefaultScriptDialogsEnabled(FALSE);
        if (ComPtr<ICoreWebView2Settings3> S3; SUCCEEDED(Settings.As(&S3))) {
            S3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
        }
        if (ComPtr<ICoreWebView2Settings4> S4; SUCCEEDED(Settings.As(&S4))) {
            S4->put_IsPasswordAutosaveEnabled(FALSE);
            S4->put_IsGeneralAutofillEnabled(FALSE);
        }

        WebView->add_NavigationStarting(
            Callback<ICoreWebView2NavigationStartingEventHandler>([this](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* Args) -> HRESULT {
                LPWSTR Uri = nullptr;
                Args->get_Uri(&Uri);
                const std::wstring Url = Uri ? Uri : L"";
                CoTaskMemFree(Uri);
                // Sent to the consent page: no valid answer is stored (or only a pending one).
                // Store reject-all and retry the track once; a hidden window can't click.
                if (HostForLog(Url) == "consent.youtube.com" && !bConsentRetried && !CurrentWatchUrl.empty()) {
                    Args->put_Cancel(TRUE);
                    bConsentRetried = true;
                    SetRejectAllConsent();
                    YTM_LOG(LogFallback, Info, "Consent page intercepted; stored reject-all and retrying");
                    WebView->Navigate(CurrentWatchUrl.c_str());
                    return S_OK;
                }
                if (!FallbackProtocol::IsAllowedNavigation(Url)) {
                    Args->put_Cancel(TRUE);
                    YTM_LOG(LogFallback, Warning, "Fallback blocked navigation to '{}'", HostForLog(Url));
                }
                return S_OK;
            }).Get(),
            nullptr);
        WebView->add_FrameNavigationStarting(
            Callback<ICoreWebView2NavigationStartingEventHandler>([](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* Args) -> HRESULT {
                LPWSTR Uri = nullptr;
                Args->get_Uri(&Uri);
                const std::wstring Url = Uri ? Uri : L"";
                CoTaskMemFree(Uri);
                if (Url != L"about:blank" && !FallbackProtocol::IsAllowedRequest(Url)) {
                    Args->put_Cancel(TRUE);
                }
                return S_OK;
            }).Get(),
            nullptr);
        WebView->add_NavigationCompleted(
            Callback<ICoreWebView2NavigationCompletedEventHandler>([this](ICoreWebView2* Sender, ICoreWebView2NavigationCompletedEventArgs* Args) -> HRESULT {
                BOOL bSuccess = FALSE;
                Args->get_IsSuccess(&bSuccess);
                LPWSTR Uri = nullptr;
                Sender->get_Source(&Uri);
                const std::wstring Url = Uri ? Uri : L"";
                CoTaskMemFree(Uri);
                YTM_LOG(LogFallback, Info, "Fallback navigation to '{}' {}", HostForLog(Url), bSuccess ? "completed" : "failed");
                if (!bSuccess && Url != L"about:blank" && HasLoadedTrack()) {
                    COREWEBVIEW2_WEB_ERROR_STATUS Status{};
                    Args->get_WebErrorStatus(&Status);
                    YTM_LOG(LogFallback, Error, "Fallback page failed to load (web error {})", static_cast<int>(Status));
                    SetState(PlayerState::Error);
                }
                return S_OK;
            }).Get(),
            nullptr);
        WebView->add_NewWindowRequested(
            Callback<ICoreWebView2NewWindowRequestedEventHandler>([](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* Args) -> HRESULT {
                Args->put_Handled(TRUE); // no popups, ever
                return S_OK;
            }).Get(),
            nullptr);
        WebView->add_PermissionRequested(
            Callback<ICoreWebView2PermissionRequestedEventHandler>([](ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* Args) -> HRESULT {
                Args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY); // mic, camera, notifications, ...
                return S_OK;
            }).Get(),
            nullptr);
        if (ComPtr<ICoreWebView2_4> WebView4; SUCCEEDED(WebView.As(&WebView4))) {
            WebView4->add_DownloadStarting(
                Callback<ICoreWebView2DownloadStartingEventHandler>([](ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs* Args) -> HRESULT {
                    Args->put_Cancel(TRUE);
                    return S_OK;
                }).Get(),
                nullptr);
        }
        WebView->add_ProcessFailed(
            Callback<ICoreWebView2ProcessFailedEventHandler>([this](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* Args) -> HRESULT {
                COREWEBVIEW2_PROCESS_FAILED_KIND Kind{};
                Args->get_ProcessFailedKind(&Kind);
                YTM_LOG(LogFallback, Error, "Fallback WebView2 process failed (kind {})", static_cast<int>(Kind));
                SetState(PlayerState::Error);
                return S_OK;
            }).Get(),
            nullptr);

        // Request allowlist (3.8.1): every request of every kind passes through here. A plain
        // AddWebResourceRequestedFilter only sees the document's own requests; service-worker
        // and shared-worker fetches bypass it, so ask for every source kind where the runtime
        // has the API (ICoreWebView2_22; every runtime that passes WebView2Runtime has it).
        if (ComPtr<ICoreWebView2_22> WebView22; SUCCEEDED(WebView.As(&WebView22)) &&
            SUCCEEDED(WebView22->AddWebResourceRequestedFilterWithRequestSourceKinds(L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL,
                                                                                     COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS_ALL))) {
            YTM_LOG(LogFallback, Debug, "Fallback request filter covers documents, service workers and shared workers");
        } else {
            WebView->AddWebResourceRequestedFilter(L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
            YTM_LOG(LogFallback, Warning, "WebView2 lacks source-kind filters; worker requests are not filtered (navigation allowlist still applies)");
        }
        WebView->add_WebResourceRequested(
            Callback<ICoreWebView2WebResourceRequestedEventHandler>([this](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* Args) -> HRESULT {
                ComPtr<ICoreWebView2WebResourceRequest> Request;
                Args->get_Request(&Request);
                LPWSTR Uri = nullptr;
                Request->get_Uri(&Uri);
                const std::wstring Url = Uri ? Uri : L"";
                CoTaskMemFree(Uri);
                if (!FallbackProtocol::IsAllowedRequest(Url)) {
                    BlockRequest(Args, Url);
                }
                return S_OK;
            }).Get(),
            nullptr);

        // The only inbound channel: messages from the top-level music.youtube.com document.
        WebView->add_WebMessageReceived(
            Callback<ICoreWebView2WebMessageReceivedEventHandler>([this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* Args) -> HRESULT {
                LPWSTR Source = nullptr;
                Args->get_Source(&Source);
                const std::wstring SourceUrl = Source ? Source : L"";
                CoTaskMemFree(Source);
                if (!SourceUrl.starts_with(L"https://music.youtube.com/")) {
                    return S_OK;
                }
                LPWSTR Json = nullptr;
                if (FAILED(Args->get_WebMessageAsJson(&Json)) || !Json) {
                    return S_OK;
                }
                const std::string Text = Narrow(Json);
                CoTaskMemFree(Json);
                if (const auto Event = FallbackProtocol::ParsePageMessage(Text)) {
                    OnPageMessage(*Event);
                } else {
                    YTM_LOG(LogFallback, Warning, "Fallback ignored a malformed page message ({} bytes)", Text.size());
                }
                return S_OK;
            }).Get(),
            nullptr);

        WebView->AddScriptToExecuteOnDocumentCreated(std::wstring(FallbackProtocol::ControllerScript()).c_str(), nullptr);
    }

    /**
     * UI thread: a fresh profile is sent to consent.youtube.com, which a hidden window can't
     * answer. If no consent choice is stored yet, store "reject all" (SOCS=CAI, the same
     * choice the engine's API calls send). An existing choice is never overwritten. Ready is
     * reported only afterwards, so the first navigation already carries the cookie.
     */
    void SeedConsentThenReady() {
        ComPtr<ICoreWebView2_2> WebView2;
        ComPtr<ICoreWebView2CookieManager> Cookies;
        if (FAILED(WebView.As(&WebView2)) || FAILED(WebView2->get_CookieManager(&Cookies))) {
            YTM_LOG(LogFallback, Warning, "No cookie manager; the consent page may block playback");
            MarkReady(std::nullopt);
            return;
        }
        Cookies->GetCookies(L"https://music.youtube.com",
            Callback<ICoreWebView2GetCookiesCompletedHandler>([this, Cookies](HRESULT Result, ICoreWebView2CookieList* List) -> HRESULT {
                bool bHasConsent = false;
                UINT Count = 0;
                if (SUCCEEDED(Result) && List) {
                    List->get_Count(&Count);
                }
                for (UINT I = 0; I < Count && !bHasConsent; ++I) {
                    ComPtr<ICoreWebView2Cookie> Cookie;
                    LPWSTR Name = nullptr;
                    if (SUCCEEDED(List->GetValueAtIndex(I, &Cookie)) && SUCCEEDED(Cookie->get_Name(&Name)) && Name) {
                        // CONSENT=PENDING+... is what the consent page sets while unanswered; only SOCS is an answer.
                        bHasConsent = std::wstring_view(Name) == L"SOCS";
                    }
                    CoTaskMemFree(Name);
                }
                YTM_LOG(LogFallback, Debug, "Consent check: {} cookies, SOCS present: {}", Count, bHasConsent);
                if (!bHasConsent) {
                    SetRejectAllConsent();
                    YTM_LOG(LogFallback, Info, "No consent choice stored; set reject-all (SOCS=CAI)");
                }
                YTM_LOG(LogFallback, Info, "Fallback player ready");
                MarkReady(std::nullopt);
                return S_OK;
            }).Get());
    }

    /** UI thread: stores YouTube's "reject all" consent answer (SOCS=CAI) in the profile. */
    void SetRejectAllConsent() {
        ComPtr<ICoreWebView2_2> WebView2;
        ComPtr<ICoreWebView2CookieManager> Cookies;
        ComPtr<ICoreWebView2Cookie> Socs;
        if (FAILED(WebView.As(&WebView2)) || FAILED(WebView2->get_CookieManager(&Cookies)) ||
            FAILED(Cookies->CreateCookie(L"SOCS", L"CAI", L".youtube.com", L"/", &Socs))) {
            return;
        }
        Socs->put_IsSecure(TRUE);
        Socs->put_Expires(static_cast<double>(std::time(nullptr)) + 400.0 * 24 * 3600);
        Cookies->AddOrUpdateCookie(Socs.Get());
    }

    void MarkReady(std::optional<Error> Failure) {
        {
            std::scoped_lock Lock(Mutex);
            bReady = !Failure;
            StartError = std::move(Failure);
            bStarted = true;
        }
        ReadyCv.notify_all();
    }

    static LRESULT CALLBACK WndProc(HWND Hwnd, UINT Message, WPARAM WParam, LPARAM LParam) {
        auto* Self = reinterpret_cast<Impl*>(GetWindowLongPtrW(Hwnd, GWLP_USERDATA));
        switch (Message) {
            case WmRunCommands:
                if (Self) {
                    std::deque<std::function<void()>> Pending;
                    {
                        std::scoped_lock Lock(Self->Mutex);
                        Pending.swap(Self->Commands);
                    }
                    for (auto& Command : Pending) {
                        Command();
                    }
                }
                return 0;
            case WM_SIZE:
                if (Self && Self->Controller) {
                    RECT Bounds;
                    GetClientRect(Hwnd, &Bounds);
                    Self->Controller->put_Bounds(Bounds);
                }
                return 0;
            case WM_CLOSE:
                DestroyWindow(Hwnd);
                return 0;
            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;
            default:
                return DefWindowProcW(Hwnd, Message, WParam, LParam);
        }
    }

    /** UI thread body. */
    void Run() {
        const HRESULT ComInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        const HINSTANCE Instance = GetModuleHandleW(nullptr);
        WNDCLASSEXW Class{sizeof(WNDCLASSEXW)};
        Class.lpfnWndProc = &Impl::WndProc;
        Class.hInstance = Instance;
        Class.lpszClassName = WindowClassName;
        RegisterClassExW(&Class);
        HWND Created = CreateWindowExW(0, WindowClassName, L"Unrecorded fallback player", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 960, 640, nullptr,
                                       nullptr, Instance, nullptr);
        if (!Created) {
            MarkReady(Error{ErrorCode::Unknown, "could not create the fallback window"});
            if (SUCCEEDED(ComInit)) {
                CoUninitialize();
            }
            return;
        }
        SetWindowLongPtrW(Created, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        {
            std::scoped_lock Lock(Mutex);
            Window = Created;
        }
        if (Options.bVisible) {
            ShowWindow(Created, SW_SHOW);
        }

        // A runtime with a known exploited bug never gets the signed-in profile (ADR-0022).
        if (Result<WebView2Runtime::Installation> Runtime = WebView2Runtime::CheckInstalled(); !Runtime) {
            MarkReady(Runtime.error());
            DestroyWindow(Created);
        } else {
            BrowserFolder = Runtime->BrowserFolder;
            CreateEnvironment();
        }

        MSG Msg;
        while (GetMessageW(&Msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&Msg);
            DispatchMessageW(&Msg);
        }
        {
            std::scoped_lock Lock(Mutex);
            Window = nullptr;
            Commands.clear();
        }
        if (Controller) {
            Controller->Close();
        }
        WebView.Reset();
        Controller.Reset();
        Environment.Reset();
        UnregisterClassW(WindowClassName, Instance);
        if (SUCCEEDED(ComInit)) {
            CoUninitialize();
        }
    }

    /** Fixed Version runtime folder chosen by CheckInstalled (empty = Evergreen). */
    std::filesystem::path BrowserFolder;

    /** UI thread: creates the environment and controller; failures go to MarkReady and close the window. */
    void CreateEnvironment() {
        HWND Host = Window;
        std::error_code Ec;
        std::filesystem::create_directories(Options.ProfileDirectory, Ec);
        const auto EnvOptions = WebView2Shared::MakeOptions();
        const HRESULT EnvResult = CreateCoreWebView2EnvironmentWithOptions(BrowserFolder.empty() ? nullptr : BrowserFolder.c_str(),
                                                                           Options.ProfileDirectory.c_str(), EnvOptions.Get(),
            Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([this](HRESULT Result, ICoreWebView2Environment* Env) -> HRESULT {
                if (FAILED(Result) || !Env) {
                    MarkReady(Error{ErrorCode::Unknown, std::format("WebView2 environment failed (0x{:08x})", static_cast<unsigned>(Result))});
                    PostMessageW(Window, WM_CLOSE, 0, 0);
                    return S_OK;
                }
                Environment = Env;
                return Env->CreateCoreWebView2Controller(Window,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>([this](HRESULT Result, ICoreWebView2Controller* Created) -> HRESULT {
                        if (FAILED(Result) || !Created) {
                            MarkReady(Error{ErrorCode::Unknown, std::format("WebView2 controller failed (0x{:08x})", static_cast<unsigned>(Result))});
                            PostMessageW(Window, WM_CLOSE, 0, 0);
                            return S_OK;
                        }
                        Controller = Created;
                        Controller->get_CoreWebView2(&WebView);
                        // Visible to Chromium even when the window is hidden, so media isn't suspended.
                        Controller->put_IsVisible(TRUE);
                        RECT Bounds;
                        GetClientRect(Window, &Bounds);
                        Controller->put_Bounds(Bounds);
                        ConfigureWebView();
                        SeedConsentThenReady();
                        return S_OK;
                    }).Get());
            }).Get());
        if (FAILED(EnvResult)) {
            MarkReady(Error{ErrorCode::Unknown, std::format("WebView2 runtime unavailable (0x{:08x})", static_cast<unsigned>(EnvResult))});
            DestroyWindow(Host);
        }
    }
};

FallbackBackend::FallbackBackend(FallbackOptions InOptions) : Pimpl(std::make_unique<Impl>()) {
    Pimpl->Options = std::move(InOptions);
}

FallbackBackend::~FallbackBackend() {
    HWND Target = nullptr;
    {
        std::scoped_lock Lock(Pimpl->Mutex);
        Target = Pimpl->Window;
    }
    if (Target) {
        PostMessageW(Target, WM_CLOSE, 0, 0);
    }
    if (Pimpl->UiThread.joinable()) {
        Pimpl->UiThread.join();
    }
}

Result<void> FallbackBackend::Start() {
    {
        std::scoped_lock Lock(Pimpl->Mutex);
        if (Pimpl->bReady) {
            return {};
        }
        if (Pimpl->UiThread.joinable()) {
            return MakeError(ErrorCode::InvalidState, "fallback player already starting or failed");
        }
    }
    Pimpl->UiThread = std::jthread([Self = Pimpl.get()] { Self->Run(); });
    std::unique_lock Lock(Pimpl->Mutex);
    if (!Pimpl->ReadyCv.wait_for(Lock, Pimpl->Options.StartTimeout, [&] { return Pimpl->bStarted; })) {
        return MakeError(ErrorCode::Timeout, "fallback player did not start in time");
    }
    if (Pimpl->StartError) {
        return std::unexpected(*Pimpl->StartError);
    }
    return {};
}

Result<void> FallbackBackend::Load(const std::string& VideoId) {
    static const std::regex VideoIdPattern("^[A-Za-z0-9_-]{11}$");
    if (!std::regex_match(VideoId, VideoIdPattern)) {
        return MakeError(ErrorCode::InvalidArgument, "bad video id");
    }
    {
        std::scoped_lock Lock(Pimpl->Mutex);
        if (!Pimpl->bReady || !Pimpl->Window) {
            return MakeError(ErrorCode::InvalidState, "fallback player is not running");
        }
        Pimpl->LoadedId = VideoId;
        Pimpl->bReconcilePending = true;
    }
    Pimpl->PositionMs = 0;
    Pimpl->DurationMs = 0;
    Pimpl->bAd = false;
    Pimpl->SetState(PlayerState::Loading);
    const std::wstring Url = L"https://music.youtube.com/watch?v=" + std::wstring(VideoId.begin(), VideoId.end());
    Pimpl->Post([Self = Pimpl.get(), Url] {
        Self->CurrentWatchUrl = Url;
        Self->bConsentRetried = false;
        if (Self->WebView) {
            Self->WebView->Navigate(Url.c_str());
        }
    });
    YTM_LOG(LogFallback, Info, "Fallback loading {}", VideoId);
    return {};
}

void FallbackBackend::Play() {
    {
        std::scoped_lock Lock(Pimpl->Mutex);
        Pimpl->bWantPlaying = true;
    }
    Pimpl->PostToPage(R"({"cmd":"play"})");
}

void FallbackBackend::Pause() {
    {
        std::scoped_lock Lock(Pimpl->Mutex);
        Pimpl->bWantPlaying = false;
    }
    Pimpl->PostToPage(R"({"cmd":"pause"})");
}

void FallbackBackend::Seek(const std::chrono::milliseconds Position) {
    Pimpl->PostToPage(std::format(R"({{"cmd":"seek","ms":{}}})", std::max<long long>(0, Position.count())));
}

void FallbackBackend::Stop() {
    {
        std::scoped_lock Lock(Pimpl->Mutex);
        Pimpl->bWantPlaying = false;
        Pimpl->LoadedId.clear();
    }
    Pimpl->Post([Self = Pimpl.get()] {
        if (Self->WebView) {
            Self->WebView->Navigate(L"about:blank");
        }
    });
    Pimpl->PositionMs = 0;
    Pimpl->DurationMs = 0;
    Pimpl->SetState(PlayerState::Idle);
}

void FallbackBackend::SetVolume(const float Linear) {
    const float Clamped = std::clamp(Linear, 0.0f, 1.0f);
    {
        std::scoped_lock Lock(Pimpl->Mutex);
        Pimpl->Volume = Clamped;
    }
    Pimpl->PostToPage(std::format(R"({{"cmd":"volume","value":{}}})", Clamped * Clamped * Clamped)); // perceptual, as in Player
}

PlayerState FallbackBackend::GetState() const {
    return Pimpl->State.load();
}

std::chrono::milliseconds FallbackBackend::GetPosition() const {
    return std::chrono::milliseconds{Pimpl->PositionMs.load()};
}

std::chrono::milliseconds FallbackBackend::GetDuration() const {
    return std::chrono::milliseconds{Pimpl->DurationMs.load()};
}

void FallbackBackend::SetStateCallback(StateCallback Callback) {
    std::scoped_lock Lock(Pimpl->Mutex);
    Pimpl->OnState = std::move(Callback);
}

bool FallbackBackend::IsPlayingAd() const {
    return Pimpl->bAd.load();
}

} // namespace unsignedhx
