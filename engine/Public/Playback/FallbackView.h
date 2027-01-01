#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

#include "engine/Public/Playback/FallbackBackend.h"

namespace unsignedhx {
    /**
     * @brief A WebView the platform owns, hosting the fallback page (Android: the foreground
     *        WebView in MainActivity, ADR-0258, ADR-0349).
     *
     * Calls come from engine threads; the implementation hops to its UI thread and never blocks
     * on the page. The view enforces the navigation and request allowlists itself and delivers
     * page messages to FallbackViewHost::OnPageMessage with their source.
     */
    /** @brief What IFallbackView::Open managed. */
    enum class FallbackViewOpen : std::uint8_t {
        /** The WebView exists (new or already open). */
        Opened,
        /** Not now: the app is in the background or the activity is gone. */
        Unavailable,
        /** The system WebView lacks document-start scripts or web message listeners (too old). */
        Outdated,
    };

    class IFallbackView {
    public:
        virtual ~IFallbackView() = default;
        /** Creates the WebView if needed. */
        virtual FallbackViewOpen Open() = 0;
        /** Top-level navigation (always a music.youtube.com watch URL built by the engine). */
        virtual void Navigate(const std::string& Url) = 0;
        /** A command for the controller script (a fixed JSON shape built by the engine). */
        virtual void PostToPage(const std::string& Json) = 0;
        /** Blank page, then destroy the WebView. */
        virtual void Close() = 0;
    };

    /**
     * @brief Where the platform plugs its fallback WebView in, and the one inbound gate for its
     *        page messages (ADR-0349). The process uses Get(); tests build their own.
     *
     * Inbound: OnPageMessage accepts a message only from the main frame of exactly
     * `https://music.youtube.com`, and only if FallbackProtocol::ParsePageMessage (the desktop's
     * strict parser) accepts its shape; everything else is counted and dropped.
     * Foreground: the platform reports whether the app is visible; the fallback plays only then
     * (free accounts can't play in the background, as on YouTube's own free tier, ADR-0008).
     */
    class FallbackViewHost {
    public:
        /** Validated page events. */
        using EventSink = std::function<void(const FallbackProtocol::PageEvent&)>;
        /** Foreground changes (true = visible). */
        using ForegroundSink = std::function<void(bool)>;

        /** @brief The process-wide host the Android FallbackBackend uses. */
        static FallbackViewHost& Get();

        /** @brief The platform registers its view (nullptr: none, e.g. the activity is gone). */
        void SetView(std::shared_ptr<IFallbackView> View);
        /** @brief The registered view, or null. */
        std::shared_ptr<IFallbackView> GetView() const;

        /** @brief The app became visible (true) or went to the background (false). */
        void SetForeground(bool bForeground);
        /** @brief True while the app is visible. */
        bool IsForeground() const { return bForegroundNow.load(); }

        /** @brief The backend that listens (one at a time); empty functions detach it. */
        void SetSinks(EventSink OnEvent, ForegroundSink OnForeground);

        /**
         * @brief One message from the page (the WebView's web message listener).
         * @param SourceOrigin The frame's origin as the WebView reports it.
         * @param bMainFrame True for the top-level document.
         * @return True if it was accepted and delivered.
         */
        bool OnPageMessage(std::string_view SourceOrigin, bool bMainFrame, std::string_view Json);

        /** @brief True for the main frame of exactly `https://music.youtube.com`. */
        static bool IsAllowedSource(std::string_view SourceOrigin, bool bMainFrame);
        /** @brief `https://music.youtube.com/watch?v=<id>`, or empty if the id isn't 11 of [A-Za-z0-9_-]. */
        static std::string WatchUrl(std::string_view VideoId);

        /** @brief Counters for tests and diagnostics (no content). */
        struct Stats {
            std::uint64_t Accepted = 0;
            std::uint64_t RejectedSource = 0;
            std::uint64_t RejectedShape = 0;
        };
        Stats GetStats() const;

    private:
        mutable std::mutex Mutex;
        /** Held while a sink runs, so SetSinks (a backend detaching) never races a call into it. */
        std::mutex DispatchMutex;
        std::shared_ptr<IFallbackView> View;
        EventSink OnEvent;
        ForegroundSink OnForeground;
        std::atomic<bool> bForegroundNow{false};
        Stats Counters;
    };

    /**
     * @brief The platform-independent half of a fallback player hosted in a platform WebView
     *        (Android's FallbackBackend forwards every call here, ADR-0349): the same PageSync
     *        rules as the desktop's WebView2 backend, plus foreground-only play.
     *
     * Public methods never block on the page. Play while the app is in the background is refused
     * (the state stays Paused); going to the background pauses the page.
     */
    class WebViewFallbackDriver {
    public:
        explicit WebViewFallbackDriver(FallbackViewHost& InHost);
        ~WebViewFallbackDriver();
        WebViewFallbackDriver(const WebViewFallbackDriver&) = delete;
        WebViewFallbackDriver& operator=(const WebViewFallbackDriver&) = delete;

        /** @brief InvalidState if no view is registered or the app is in the background; Unknown if the view can't open. */
        Result<void> Start();
        Result<void> Load(const std::string& VideoId);
        void Play();
        void Pause();
        void Seek(std::chrono::milliseconds Position);
        void Stop();
        void SetVolume(float Linear);
        PlayerState GetState() const { return State.load(); }
        std::chrono::milliseconds GetPosition() const { return std::chrono::milliseconds{PositionMs.load()}; }
        std::chrono::milliseconds GetDuration() const { return std::chrono::milliseconds{DurationMs.load()}; }
        bool IsPlayingAd() const { return bAd.load(); }
        void SetStateCallback(IPlaybackBackend::StateCallback Callback);

    private:
        void OnEvent(const FallbackProtocol::PageEvent& Event);
        void OnForeground(bool bForeground);
        void Post(const std::string& Json);
        void SetState(PlayerState NewState);

        FallbackViewHost& Host;
        mutable std::mutex Mutex;
        FallbackProtocol::PageSync Sync;
        IPlaybackBackend::StateCallback OnState;
        std::atomic<PlayerState> State{PlayerState::Idle};
        std::atomic<std::int64_t> PositionMs{0};
        std::atomic<std::int64_t> DurationMs{0};
        std::atomic<bool> bAd{false};
        bool bStarted = false;
    };
} // namespace unsignedhx
