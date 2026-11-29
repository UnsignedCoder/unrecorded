#include "engine/Public/Playback/FallbackBackend.h"

#include <algorithm>
#include <array>
#include <cwctype>
#include <regex>

#include "engine/Public/Core/Json.h"

namespace unsignedhx::FallbackProtocol {

namespace {
    /** Lower-cased host of an https URL; empty if not https or if it has userinfo. */
    std::wstring HttpsHost(const std::wstring_view Url) {
        constexpr std::wstring_view Scheme = L"https://";
        if (Url.size() <= Scheme.size()) {
            return {};
        }
        for (std::size_t I = 0; I < Scheme.size(); ++I) {
            if (std::towlower(Url[I]) != Scheme[I]) {
                return {};
            }
        }
        std::wstring_view Rest = Url.substr(Scheme.size());
        Rest = Rest.substr(0, Rest.find_first_of(L"/?#"));
        if (Rest.find(L'@') != std::wstring_view::npos || Rest.find(L'\\') != std::wstring_view::npos) {
            return {};
        }
        Rest = Rest.substr(0, Rest.find(L':'));
        std::wstring Host(Rest);
        for (wchar_t& C : Host) {
            C = static_cast<wchar_t>(std::towlower(C));
        }
        return Host;
    }

    bool IsOrSubdomainOf(const std::wstring& Host, const std::wstring_view Root) {
        return Host == Root || (Host.size() > Root.size() && Host.ends_with(Root) && Host[Host.size() - Root.size() - 1] == L'.');
    }
} // namespace

std::optional<PageEvent> ParsePageMessage(const std::string_view Json) {
    Result<nlohmann::json> Doc = ParseJson(Json, JsonLimits{.MaxDepth = 2, .MaxBytes = 4096});
    if (!Doc || !Doc->is_object() || Doc->size() != 6) {
        return std::nullopt;
    }
    const nlohmann::json& J = *Doc;
    const auto Has = [&](const char* Key, auto Check) { const auto It = J.find(Key); return It != J.end() && Check(*It); };
    constexpr std::int64_t MaxMs = 24ll * 3600 * 1000;
    const auto IsMs = [](const nlohmann::json& V) { return V.is_number_integer() && V.get<std::int64_t>() >= 0 && V.get<std::int64_t>() <= MaxMs; };
    if (!Has("type", [](const nlohmann::json& V) { return V.is_string() && V.get<std::string>() == "state"; }) ||
        !Has("state", [](const nlohmann::json& V) { return V.is_string(); }) || !Has("positionMs", IsMs) || !Has("durationMs", IsMs) ||
        !Has("ad", [](const nlohmann::json& V) { return V.is_boolean(); }) || !Has("videoId", [](const nlohmann::json& V) { return V.is_string(); })) {
        return std::nullopt;
    }
    static constexpr std::array<std::pair<std::string_view, PlayerState>, 5> States = {{
        {"buffering", PlayerState::Buffering},
        {"playing", PlayerState::Playing},
        {"paused", PlayerState::Paused},
        {"ended", PlayerState::Ended},
        {"error", PlayerState::Error},
    }};
    PageEvent Event;
    const std::string StateText = J["state"].get<std::string>();
    bool bKnown = false;
    for (const auto& [Name, State] : States) {
        if (StateText == Name) {
            Event.State = State;
            bKnown = true;
        }
    }
    if (!bKnown) {
        return std::nullopt;
    }
    Event.VideoId = J["videoId"].get<std::string>();
    static const std::regex VideoIdPattern("^[A-Za-z0-9_-]{11}$");
    if (!Event.VideoId.empty() && !std::regex_match(Event.VideoId, VideoIdPattern)) {
        return std::nullopt;
    }
    Event.Position = std::chrono::milliseconds{J["positionMs"].get<std::int64_t>()};
    Event.Duration = std::chrono::milliseconds{J["durationMs"].get<std::int64_t>()};
    Event.bAd = J["ad"].get<bool>();
    return Event;
}

bool IsAllowedRequest(const std::wstring_view Url) {
    const std::wstring Host = HttpsHost(Url);
    if (Host.empty()) {
        return false;
    }
    static constexpr std::array<std::wstring_view, 11> Roots = {
        L"youtube.com", L"googlevideo.com", L"ytimg.com",       L"ggpht.com",           L"googleusercontent.com", L"gstatic.com",
        L"google.com",  L"googleapis.com",  L"doubleclick.net", L"googleadservices.com", L"googlesyndication.com",
    };
    for (const std::wstring_view Root : Roots) {
        if (IsOrSubdomainOf(Host, Root)) {
            return true;
        }
    }
    // Google's country domains (google.com.ng, google.de, google.co.uk), which ad
    // measurement uses. Exactly `[www.]google.` + one or two short labels.
    static const std::wregex CountryGoogle(LR"(^(www\.)?google\.(com?\.)?[a-z]{2}$)");
    return std::regex_match(Host, CountryGoogle);
}

bool IsAllowedNavigation(const std::wstring_view Url) {
    if (Url == L"about:blank") {
        return true;
    }
    const std::wstring Host = HttpsHost(Url);
    return Host == L"music.youtube.com" || Host == L"consent.youtube.com" || Host == L"accounts.google.com";
}

std::wstring_view ControllerScript() {
    // Runs in the page. It only reads the <video> element and reports its state; commands
    // from the engine are a fixed set with checked arguments. The `v=` is reported so the
    // engine can ignore YouTube Music's own autoplay into another track.
    static constexpr std::wstring_view Script = LR"JS((() => {
  if (window.top !== window || location.hostname !== 'music.youtube.com') return;
  const wv = window.chrome && window.chrome.webview;
  if (!wv) return;
  let video = null, lastSent = 0, holdEnded = false;
  // The volume the engine asked for (null until it sends one). YouTube Music's own player
  // sets video.volume and video.muted itself (new media element, ads, resume), so this is
  // re-applied whenever the element reports a change. At most 20 corrections a second, so
  // a page that keeps fighting it can't spin the loop.
  let wantVolume = null, fixes = 0, fixWindow = 0;
  const applyVolume = (v) => {
    if (wantVolume === null || !v) return;
    const muted = wantVolume === 0;
    const off = Math.abs(v.volume - wantVolume) > 0.001 || v.muted !== muted;
    if (!off) return;
    const now = Date.now();
    if (now - fixWindow >= 1000) { fixWindow = now; fixes = 0; }
    if (++fixes > 20) return;
    v.volume = wantVolume;
    v.muted = muted;
  };
  const currentId = () => new URLSearchParams(location.search).get('v') || '';
  const stateOf = (v) => holdEnded || v.ended ? 'ended' : (v.paused ? 'paused' : (v.readyState < 3 ? 'buffering' : 'playing'));
  const send = (state) => {
    const v = video;
    const dur = v && Number.isFinite(v.duration) ? Math.round(v.duration * 1000) : 0;
    wv.postMessage({
      type: 'state', state,
      positionMs: v ? Math.min(86400000, Math.max(0, Math.round(v.currentTime * 1000))) : 0,
      durationMs: Math.min(86400000, Math.max(0, dur)),
      ad: !!document.querySelector('.ad-showing, .ad-interrupting'),
      videoId: currentId(),
    });
  };
  const attach = (v) => {
    if (video === v) return;
    video = v;
    for (const e of ['playing', 'pause', 'waiting', 'seeked', 'durationchange', 'loadedmetadata']) {
      v.addEventListener(e, () => {
        // After the requested track ends, hold it there instead of following YTM's autoplay.
        if (holdEnded && e === 'playing') v.pause();
        applyVolume(v);
        send(stateOf(v));
      });
    }
    v.addEventListener('volumechange', () => applyVolume(v));
    applyVolume(v);
    v.addEventListener('ended', () => { holdEnded = true; send('ended'); });
    v.addEventListener('timeupdate', () => {
      const now = Date.now();
      if (now - lastSent >= 500) { lastSent = now; send(stateOf(v)); }
    });
    v.addEventListener('error', () => send('error'));
    send(stateOf(v));
  };
  new MutationObserver(() => {
    const v = document.querySelector('video');
    if (v) attach(v);
  }).observe(document, { childList: true, subtree: true }); // documentElement may not exist yet
  wv.addEventListener('message', (e) => {
    const m = e.data;
    if (!m || typeof m !== 'object') return;
    // The wanted volume is kept even before a <video> exists, and applied once one does.
    if (m.cmd === 'volume') {
      if (Number.isFinite(m.value)) { wantVolume = Math.min(1, Math.max(0, m.value)); fixes = 0; applyVolume(video); }
      return;
    }
    if (!video) return;
    switch (m.cmd) {
      // A rejected play() (no source yet) is not an error: the next state event shows reality.
      case 'play': if (!holdEnded) video.play().catch(() => {}); break;
      case 'pause': video.pause(); break;
      case 'seek':
        if (Number.isFinite(m.ms) && m.ms >= 0) { holdEnded = false; video.currentTime = m.ms / 1000; }
        break;
    }
  });
})();)JS";
    return Script;
}

float PageVolume(const float Linear) {
    const float Clamped = std::clamp(Linear, 0.0f, 1.0f);
    return Clamped * Clamped * Clamped;
}

void PageSync::OnLoad(std::string VideoId) {
    LoadedId = std::move(VideoId);
    bReconcilePending = true;
    LastPageState.reset();
    bLastAd = false;
}

void PageSync::OnStop() {
    LoadedId.clear();
    bWantPlaying = false;
    bReconcilePending = false;
    LastPageState.reset();
    bLastAd = false;
}

void PageSync::SetVolume(const float Linear) {
    Volume = std::clamp(Linear, 0.0f, 1.0f);
}

std::optional<PageSync::Actions> PageSync::OnEvent(const PageEvent& Event) {
    if (LoadedId.empty()) {
        return std::nullopt;
    }
    Actions Out;
    if (!Event.VideoId.empty() && Event.VideoId != LoadedId) {
        Out.bOtherTrack = true;
        return Out;
    }
    if (Event.State == PlayerState::Error) {
        LastPageState = Event.State;
        return Out;
    }
    // YouTube's player can reset the element's volume or mute whenever its state or ad flag
    // changes, so re-assert ours on every such change (not on every 500 ms position tick).
    if (bReconcilePending || LastPageState != Event.State || bLastAd != Event.bAd) {
        Out.PageVolume = FallbackProtocol::PageVolume(Volume);
    }
    if (bReconcilePending) {
        bReconcilePending = false;
        Out.bSendPlay = bWantPlaying && Event.State == PlayerState::Paused;
        Out.bSendPause = !bWantPlaying && (Event.State == PlayerState::Playing || Event.State == PlayerState::Buffering);
    }
    LastPageState = Event.State;
    bLastAd = Event.bAd;
    return Out;
}

} // namespace unsignedhx::FallbackProtocol
