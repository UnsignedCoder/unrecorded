#include "engine/Public/Playback/FallbackView.h"

#include <format>
#include <regex>

#include "engine/Public/Core/LogCategories.h"

// The fallback player in a platform WebView (ADR-0349): the inbound gate and the portable driver.
// Android's FallbackBackend (Private/Platform/Android/FallbackBackend.cpp) is a thin wrapper over
// WebViewFallbackDriver; the desktop tests drive both with a fake view.

namespace unsignedhx {

// --- FallbackViewHost ---

FallbackViewHost& FallbackViewHost::Get() {
    static FallbackViewHost Instance;
    return Instance;
}

void FallbackViewHost::SetView(std::shared_ptr<IFallbackView> InView) {
    std::scoped_lock Lock(Mutex);
    View = std::move(InView);
}

std::shared_ptr<IFallbackView> FallbackViewHost::GetView() const {
    std::scoped_lock Lock(Mutex);
    return View;
}

void FallbackViewHost::SetForeground(const bool bForeground) {
    if (bForegroundNow.exchange(bForeground) == bForeground) {
        return;
    }
    std::scoped_lock Dispatch(DispatchMutex); // a backend that detaches waits for this call
    ForegroundSink Sink;
    {
        std::scoped_lock Lock(Mutex);
        Sink = OnForeground;
    }
    if (Sink) {
        Sink(bForeground);
    }
}

void FallbackViewHost::SetSinks(EventSink InOnEvent, ForegroundSink InOnForeground) {
    std::scoped_lock Dispatch(DispatchMutex);
    std::scoped_lock Lock(Mutex);
    OnEvent = std::move(InOnEvent);
    OnForeground = std::move(InOnForeground);
}

bool FallbackViewHost::IsAllowedSource(const std::string_view SourceOrigin, const bool bMainFrame) {
    // An exact origin: no port, no path, no other scheme or subdomain. The WebView already limits
    // the listener to this origin (addWebMessageListener's rules); this is the second check.
    return bMainFrame && SourceOrigin == "https://music.youtube.com";
}

std::string FallbackViewHost::WatchUrl(const std::string_view VideoId) {
    static const std::regex VideoIdPattern("^[A-Za-z0-9_-]{11}$");
    if (!std::regex_match(VideoId.begin(), VideoId.end(), VideoIdPattern)) {
        return {};
    }
    return std::format("https://music.youtube.com/watch?v={}", VideoId);
}

bool FallbackViewHost::OnPageMessage(const std::string_view SourceOrigin, const bool bMainFrame, const std::string_view Json) {
    if (!IsAllowedSource(SourceOrigin, bMainFrame)) {
        std::scoped_lock Lock(Mutex);
        if (Counters.RejectedSource++ == 0) {
            YTM_LOG(LogFallback, Warning, "Dropped a page message from another frame or origin"); // never the origin or content
        }
        return false;
    }
    const std::optional<FallbackProtocol::PageEvent> Event = FallbackProtocol::ParsePageMessage(Json);
    std::scoped_lock Dispatch(DispatchMutex);
    EventSink Sink;
    {
        std::scoped_lock Lock(Mutex);
        if (!Event) {
            if (Counters.RejectedShape++ == 0) {
                YTM_LOG(LogFallback, Warning, "Dropped a malformed page message");
            }
            return false;
        }
        ++Counters.Accepted;
        Sink = OnEvent;
    }
    if (Sink) {
        Sink(*Event);
    }
    return true;
}

FallbackViewHost::Stats FallbackViewHost::GetStats() const {
    std::scoped_lock Lock(Mutex);
    return Counters;
}

// --- WebViewFallbackDriver ---

WebViewFallbackDriver::WebViewFallbackDriver(FallbackViewHost& InHost) : Host(InHost) {}

WebViewFallbackDriver::~WebViewFallbackDriver() {
    if (bStarted) {
        Host.SetSinks(nullptr, nullptr);
        if (const auto View = Host.GetView()) {
            View->Close();
        }
    }
}

Result<void> WebViewFallbackDriver::Start() {
    const std::shared_ptr<IFallbackView> View = Host.GetView();
    if (!View) {
        return MakeError(ErrorCode::InvalidState, "the fallback player needs the app on screen");
    }
    if (!Host.IsForeground()) {
        return MakeError(ErrorCode::InvalidState, "the fallback player plays only while the app is on screen");
    }
    switch (View->Open()) {
    case FallbackViewOpen::Opened:
        break;
    case FallbackViewOpen::Outdated:
        return MakeError(ErrorCode::WebViewOutdated, "the fallback player needs a newer Android System WebView");
    case FallbackViewOpen::Unavailable:
        return MakeError(ErrorCode::InvalidState, "the fallback player's WebView could not be opened");
    }
    Host.SetSinks([this](const FallbackProtocol::PageEvent& Event) { OnEvent(Event); }, [this](const bool bForeground) { OnForeground(bForeground); });
    bStarted = true;
    return {};
}

void WebViewFallbackDriver::Post(const std::string& Json) {
    if (const auto View = Host.GetView()) {
        View->PostToPage(Json);
    }
}

void WebViewFallbackDriver::SetState(const PlayerState NewState) {
    if (State.exchange(NewState) == NewState) {
        return;
    }
    IPlaybackBackend::StateCallback Callback;
    {
        std::scoped_lock Lock(Mutex);
        Callback = OnState;
    }
    if (Callback) {
        Callback(NewState);
    }
}

Result<void> WebViewFallbackDriver::Load(const std::string& VideoId) {
    const std::string Url = FallbackViewHost::WatchUrl(VideoId);
    if (Url.empty()) {
        return MakeError(ErrorCode::InvalidArgument, "not a video id");
    }
    const auto View = Host.GetView();
    if (!View || !bStarted) {
        return MakeError(ErrorCode::InvalidState, "the fallback player isn't started");
    }
    {
        std::scoped_lock Lock(Mutex);
        Sync.OnLoad(VideoId);
        PositionMs = 0;
        DurationMs = 0;
        bAd = false;
    }
    SetState(PlayerState::Buffering);
    View->Navigate(Url);
    return {};
}

void WebViewFallbackDriver::Play() {
    if (!Host.IsForeground()) {
        // Foreground only (ADR-0258): a media button or a resume with the app in the background
        // doesn't start YouTube's own player. The engine sees Paused.
        YTM_LOG(LogFallback, Info, "Play refused: the fallback player plays only while the app is on screen");
        {
            std::scoped_lock Lock(Mutex);
            Sync.SetWantPlaying(false);
        }
        if (State.load() == PlayerState::Playing || State.load() == PlayerState::Buffering) {
            SetState(PlayerState::Paused);
        }
        return;
    }
    {
        std::scoped_lock Lock(Mutex);
        Sync.SetWantPlaying(true);
    }
    Post(R"({"cmd":"play"})");
}

void WebViewFallbackDriver::Pause() {
    {
        std::scoped_lock Lock(Mutex);
        Sync.SetWantPlaying(false);
    }
    Post(R"({"cmd":"pause"})");
}

void WebViewFallbackDriver::Seek(const std::chrono::milliseconds Position) {
    if (Position.count() < 0) {
        return;
    }
    Post(std::format(R"({{"cmd":"seek","ms":{}}})", Position.count()));
}

void WebViewFallbackDriver::Stop() {
    {
        std::scoped_lock Lock(Mutex);
        Sync.OnStop();
    }
    Post(R"({"cmd":"pause"})");
    SetState(PlayerState::Idle);
}

void WebViewFallbackDriver::SetVolume(const float Linear) {
    float Wanted = 0.0f;
    {
        std::scoped_lock Lock(Mutex);
        Sync.SetVolume(Linear);
        Wanted = Sync.GetVolume();
    }
    Post(std::format(R"({{"cmd":"volume","value":{}}})", FallbackProtocol::PageVolume(Wanted)));
}

void WebViewFallbackDriver::SetStateCallback(IPlaybackBackend::StateCallback Callback) {
    std::scoped_lock Lock(Mutex);
    OnState = std::move(Callback);
}

void WebViewFallbackDriver::OnEvent(const FallbackProtocol::PageEvent& Event) {
    std::optional<FallbackProtocol::PageSync::Actions> Actions;
    float Linear = 1.0f;
    {
        std::scoped_lock Lock(Mutex);
        Actions = Sync.OnEvent(Event);
        Linear = Sync.GetVolume();
        if (Actions && !Actions->bOtherTrack) {
            PositionMs = Event.Position.count();
            DurationMs = Event.Duration.count();
            bAd = Event.bAd;
        }
    }
    if (!Actions) {
        return;
    }
    if (Actions->bOtherTrack) {
        // YouTube Music moved on to its own next track: ours has ended. Hold the page.
        if (State.load() != PlayerState::Ended) {
            Post(R"({"cmd":"pause"})");
            SetState(PlayerState::Ended);
        }
        return;
    }
    if (Actions->PageVolume) {
        Post(std::format(R"({{"cmd":"volume","value":{}}})", FallbackProtocol::PageVolume(Linear)));
    }
    if (Actions->bSendPlay && Host.IsForeground()) {
        Post(R"({"cmd":"play"})");
    }
    if (Actions->bSendPause) {
        Post(R"({"cmd":"pause"})");
        SetState(PlayerState::Paused);
        return;
    }
    if (!Host.IsForeground() && (Event.State == PlayerState::Playing || Event.State == PlayerState::Buffering)) {
        // The page started on its own while we are in the background: hold it.
        Post(R"({"cmd":"pause"})");
        SetState(PlayerState::Paused);
        return;
    }
    SetState(Event.State);
}

void WebViewFallbackDriver::OnForeground(const bool bForeground) {
    if (bForeground) {
        return; // coming back never resumes by itself: the user presses play
    }
    {
        std::scoped_lock Lock(Mutex);
        Sync.SetWantPlaying(false);
    }
    Post(R"({"cmd":"pause"})");
    const PlayerState Now = State.load();
    if (Now == PlayerState::Playing || Now == PlayerState::Buffering) {
        SetState(PlayerState::Paused);
    }
}

} // namespace unsignedhx
