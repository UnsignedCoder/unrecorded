#pragma once
#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "engine/Public/Playback/PlaybackBackend.h"

namespace unsignedhx {
    /** @brief Pure pieces of the fallback player, unit-tested offline. */
    namespace FallbackProtocol {
        /** @brief One validated state report from the controller script. */
        struct PageEvent {
            /** Mapped player state. */
            PlayerState State = PlayerState::Idle;
            /** `video.currentTime`. */
            std::chrono::milliseconds Position{0};
            /** `video.duration` (0 while unknown). */
            std::chrono::milliseconds Duration{0};
            /** True while an ad plays (free accounts). */
            bool bAd = false;
            /** The `v=` the page is on (empty if none). */
            std::string VideoId;
        };

        /**
         * @brief Validates a web message from the page against the fixed shape
         *        `{"type":"state","state":s,"positionMs":n,"durationMs":n,"ad":b,"videoId":s}`.
         *
         * The page is untrusted: unknown keys, wrong types, out-of-range numbers, an unknown
         * state or a malformed video id all reject the whole message.
         */
        std::optional<PageEvent> ParsePageMessage(std::string_view Json);

        /**
         * @brief Request allowlist (3.8.1): https only, and the host is (a subdomain of) one of
         *        youtube.com, googlevideo.com, ytimg.com, ggpht.com, googleusercontent.com, gstatic.com, google.com,
         *        googleapis.com, doubleclick.net, googleadservices.com. The ad hosts stay allowed
         *        so free accounts get YouTube's ads exactly as on the website (doc §8.1).
         */
        bool IsAllowedRequest(std::wstring_view Url);

        /** @brief Top-level navigation allowlist: https music.youtube.com, consent.youtube.com, accounts.google.com. */
        bool IsAllowedNavigation(std::wstring_view Url);

        /** @brief The script injected into every music.youtube.com document. */
        std::wstring_view ControllerScript();
    } // namespace FallbackProtocol

    /** @brief Options for the fallback player. */
    struct FallbackOptions {
        /**
         * WebView2 profile. Shared with the login window (3.8.4) so the fallback plays with the
         * signed-in session the user created there.
         */
        std::filesystem::path ProfileDirectory;
        /** Show the window (debugging, or to let the user clear a consent/bot-check page). */
        bool bVisible = false;
        /** How long Start waits for WebView2 to come up. */
        std::chrono::milliseconds StartTimeout{15'000};
    };

    /**
     * @brief Emergency playback through a hidden, locked-down WebView2 on music.youtube.com.
     *
     * Used when native resolution breaks (canary fails, SABR-only, NeedsFallback) and always
     * for signed-out or free accounts, so YouTube's own player, PoToken and ads apply.
     *
     * Threads: the WebView2 lives on its own STA thread with a message loop (WebView2 needs
     * one). Public methods only post commands to it and read an atomic state snapshot, so
     * they never block on the page.
     *
     * Lockdown: navigation and request allowlists (FallbackProtocol), new windows and
     * downloads denied, every permission request denied, DevTools and host objects off. The
     * only channel is web messages from the main music.youtube.com frame, each validated by
     * ParsePageMessage.
     *
     * @note No rate control: the Jam runs hard-seek-only on this backend (10.6.7).
     * @note Messages for a different `v=` than the loaded one (YTM's own autoplay) are
     *       treated as the end of the requested track.
     * @see docs/engine/FALLBACK_PLAYER.md
     */
    class FallbackBackend final : public IPlaybackBackend {
    public:
        explicit FallbackBackend(FallbackOptions InOptions);
        ~FallbackBackend() override;

        FallbackBackend(const FallbackBackend&) = delete;
        FallbackBackend& operator=(const FallbackBackend&) = delete;

        /**
         * @brief Starts the UI thread and WebView2 and waits until it is ready.
         * @return WebViewOutdated if the runtime is missing or older than
         *         WebView2Runtime::MinimumVersion; another error if it did not start in time.
         */
        Result<void> Start();

        const char* GetName() const override { return "fallback"; }
        /** @brief Navigates to the track's watch page. Returns once the navigation is queued. */
        Result<void> Load(const std::string& VideoId) override;
        void Play() override;
        void Pause() override;
        void Seek(std::chrono::milliseconds Position) override;
        void Stop() override;
        void SetVolume(float Linear) override;
        PlayerState GetState() const override;
        std::chrono::milliseconds GetPosition() const override;
        std::chrono::milliseconds GetDuration() const override;
        bool SupportsRateControl() const override { return false; }
        void SetStateCallback(StateCallback Callback) override;

        /** @brief True while YouTube is playing an ad (UI shows "Ad" instead of the track). */
        bool IsPlayingAd() const override;

    private:
        struct Impl;
        /** Window, WebView2 and the UI thread. */
        std::unique_ptr<Impl> Pimpl;
    };
} // namespace unsignedhx
