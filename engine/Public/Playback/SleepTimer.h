#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>

namespace unsignedhx {
    /** @brief What the sleep timer waits for (v22, ADR-0344). */
    enum class SleepTimerMode : std::uint8_t {
        /** Not running. */
        Off,
        /** A fixed time (wall clock: it counts while paused too). */
        Duration,
        /** The end of the current track. */
        EndOfTrack,
    };

    /** @brief The timer as the app shows it (Events::SleepTimerChanged). */
    struct SleepTimerState {
        SleepTimerMode Mode = SleepTimerMode::Off;
        /**
         * Time left. Duration: until the pause. EndOfTrack: of the current track (0 while it is
         * unknown, e.g. nothing playing yet).
         */
        std::chrono::milliseconds Remaining{0};
        /** Duration: the length it was started with. EndOfTrack: 0. */
        std::chrono::milliseconds Length{0};
        /** The volume is fading out (the last FadeLength). */
        bool bFading = false;

        bool operator==(const SleepTimerState&) const = default;
    };

    /**
     * @brief The sleep timer (ROADMAP 14.8.3, MOBILE_UX.md "Now Playing"): pauses after a duration
     *        or stops at the end of the track, fading the engine gain out over the last 10 s.
     *
     * The fade is a gain on top of the user's volume (PlaybackController::SetSleepGain), so the
     * volume slider never moves and the next play starts at full volume. The gain curve is
     * (remaining / 10 s)^2, which sounds even to the ear. "End of track" arms
     * PlaybackController::SetStopAfterTrack; the controller tells the timer when it fired
     * (OnStoppedAfterTrack).
     *
     * Runs its own thread (four ticks a second, twenty while fading), or none for tests, which call
     * Tick with a fake clock. Hooks are called outside the lock, one action at a time.
     */
    class SleepTimer {
    public:
        using Clock = std::chrono::steady_clock;
        /** The fade-out at the end. */
        static constexpr std::chrono::seconds FadeLength{10};
        /** Shortest and longest duration Start accepts (clamped). */
        static constexpr std::chrono::seconds MinLength{1};
        static constexpr std::chrono::hours MaxLength{24};

        struct Hooks {
            /** Clock (default steady_clock::now). */
            std::function<Clock::time_point()> Now;
            /** EndOfTrack: time left in the current track; nullopt while unknown. */
            std::function<std::optional<std::chrono::milliseconds>()> TrackRemaining;
            /** The fade gain, 0..1. */
            std::function<void(float Gain)> SetGain;
            /** Duration ran out: pause playback. */
            std::function<void()> Pause;
            /** Arms or disarms the controller's stop at the end of the track. */
            std::function<void(bool bEnabled)> SetStopAfterTrack;
            /** Every state change, and at most once per second while running; bEnded = it fired. */
            std::function<void(const SleepTimerState& State, bool bEnded)> OnChanged;
        };

        /** @param bOwnThread False: nothing ticks unless the owner calls Tick (tests). */
        explicit SleepTimer(Hooks InHooks, bool bOwnThread = true);
        ~SleepTimer();
        SleepTimer(const SleepTimer&) = delete;
        SleepTimer& operator=(const SleepTimer&) = delete;

        /** @brief Pause after Length (clamped to 1 s..24 h). Replaces a running timer. */
        void Start(std::chrono::milliseconds Length);
        /** @brief Stop when the current track ends. Replaces a running timer. */
        void StartEndOfTrack();
        /** @brief Turns the timer off and restores the gain. No-op when off. */
        void Cancel();
        /** @brief The controller stopped after the track (EndOfTrack fired). */
        void OnStoppedAfterTrack();
        /** @brief The state as of the last tick. Any thread. */
        SleepTimerState GetState() const;
        /** @brief One step: remaining time, fade gain, expiry. Called by the thread, or by tests. */
        void Tick();

        /** @brief The fade gain for Remaining: 1 above FadeLength, then (Remaining / FadeLength)^2. */
        static float GainFor(std::chrono::milliseconds Remaining);

    private:
        /** What one step decided; applied outside the lock. */
        struct Actions {
            std::optional<float> Gain;
            bool bPause = false;
            std::optional<bool> StopAfterTrack;
            bool bPublish = false;
            bool bEnded = false;
            SleepTimerState State;
        };
        Clock::time_point Now() const;
        /** Under Mutex: recompute State for the current mode; fills Out. */
        void Step(Actions& Out);
        /** Under Mutex: gain change and publish bookkeeping for State. */
        void Settle(Actions& Out, bool bForcePublish);
        void Apply(const Actions& Out);
        void Run(std::stop_token Token);

        Hooks H;
        /** Serialises the hook calls of Start/Cancel/Tick, so a stale gain never lands after a newer one. */
        std::recursive_mutex ActionMutex;
        mutable std::mutex Mutex;
        std::condition_variable_any Wake;
        SleepTimerState State;
        Clock::time_point Deadline{};
        /** The gain last sent. */
        float LastGain = 1.0f;
        /** Whole seconds of the last published Remaining (publish at most once per second). */
        long long LastPublishedSeconds = -1;
        /** Start/Cancel changed the state: the thread wakes now instead of at its next tick. */
        bool bWake = false;
        std::jthread Worker;
    };
} // namespace unsignedhx
