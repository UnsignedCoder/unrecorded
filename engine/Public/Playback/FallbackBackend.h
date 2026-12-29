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
         *        googleapis.com, doubleclick.net, googleadservices.com, googlesyndication.com, or
         *        a Google country domain (`[www.]google.` + `de`, `co.uk`, `com.ng`...). The ad
         *        hosts stay allowed so free accounts get YouTube's ads exactly as on the website
         *        (doc §8.1); docs/engine/FALLBACK_PLAYER.md has the same list.
         */
        bool IsAllowedRequest(std::string_view Url);

        /** @brief Top-level navigation allowlist: https music.youtube.com, consent.youtube.com, accounts.google.com. */
        bool IsAllowedNavigation(std::string_view Url);

        /** @brief The script injected into every music.youtube.com document (ASCII). */
        std::string_view ControllerScript();

        /**
         * @brief Volume for `video.volume`: the same cubic curve as the native Player, so the
         *        slider sounds the same on both backends.
         */
        float PageVolume(float Linear);

        /**
         * @brief The engine's half of keeping the page in line with what the user asked for.
         *
         * YouTube Music's own player resets `video.volume` and `video.muted` on its own (new
         * media element, ad breaks, resume after a pause), so the wanted volume is re-sent on
         * every change of the page's state or ad flag, not only once after a Load (bug fixed in
         * 1.0.1, ADR-0231). Pure and not thread-safe: FallbackBackend calls it under its mutex.
         */
        class PageSync {
        public:
            /** @brief What to send to the page after one event. */
            struct Actions {
                /** The page moved on to another `v=` (YTM's autoplay): ours has ended. */
                bool bOtherTrack = false;
                /** `video.volume` to send (PageVolume of the wanted linear volume), if any. */
                std::optional<float> PageVolume;
                /** Send play (the page paused itself on load while we want to play). */
                bool bSendPlay = false;
                /** Send pause (the page autoplays while we want it paused). */
                bool bSendPause = false;
            };

            /** @brief A new track is loading: the next event reconciles play/pause and volume. */
            void OnLoad(std::string VideoId);
            /** @brief Nothing is loaded any more; events are ignored until the next OnLoad. */
            void OnStop();
            /** @brief Play (true) or Pause (false) was asked for. */
            void SetWantPlaying(bool bPlaying) { bWantPlaying = bPlaying; }
            /** @brief The wanted linear volume (0 = muted), clamped to 0..1. */
            void SetVolume(float Linear);
            /** @brief The wanted linear volume. */
            float GetVolume() const { return Volume; }
            /** @brief True while the wanted volume is 0 (muted, or a fade at its bottom). */
            bool IsMuted() const { return Volume <= 0.0f; }
            /** @brief True between OnLoad and OnStop. */
            bool HasTrack() const { return !LoadedId.empty(); }
            /** @brief The loaded video id (empty when none). */
            const std::string& GetLoadedId() const { return LoadedId; }
            /** @brief Decides what to send for one validated page event; nullopt = ignore it. */
            std::optional<Actions> OnEvent(const PageEvent& Event);

        private:
            /** The `v=` of the current Load. */
            std::string LoadedId;
            /** Play/Pause as last asked for. */
            bool bWantPlaying = false;
            /** First event after a Load: bring the page in line with Play/Pause. */
            bool bReconcilePending = false;
            /** Wanted linear volume. */
            float Volume = 1.0f;
            /** Page state of the last event (to re-assert the volume when it changes). */
            std::optional<PlayerState> LastPageState;
            /** Ad flag of the last event. */
            bool bLastAd = false;
        };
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
