#include "engine/Public/Playback/SleepTimer.h"

#include <algorithm>
#include <cmath>

#include "engine/Public/Core/LogCategories.h"

// The sleep timer (v22, ADR-0344 / ADR-0345). See SleepTimer.h.

namespace unsignedhx {

namespace {
    /** Whole seconds, rounded up (what the UI shows: 0:01 until it really is over). */
    long long CeilSeconds(const std::chrono::milliseconds Ms) {
        return Ms.count() <= 0 ? 0 : (Ms.count() + 999) / 1000;
    }
} // namespace

SleepTimer::SleepTimer(Hooks InHooks, const bool bOwnThread) : H(std::move(InHooks)) {
    if (bOwnThread) {
        Worker = std::jthread([this](std::stop_token Token) { Run(Token); });
    }
}

SleepTimer::~SleepTimer() {
    Worker.request_stop();
    Wake.notify_all();
    if (Worker.joinable()) {
        Worker.join();
    }
}

float SleepTimer::GainFor(const std::chrono::milliseconds Remaining) {
    if (Remaining >= FadeLength) {
        return 1.0f;
    }
    if (Remaining.count() <= 0) {
        return 0.0f;
    }
    const float Fraction = static_cast<float>(Remaining.count()) / static_cast<float>(std::chrono::milliseconds{FadeLength}.count());
    return Fraction * Fraction;
}

SleepTimer::Clock::time_point SleepTimer::Now() const {
    return H.Now ? H.Now() : Clock::now();
}

void SleepTimer::Start(const std::chrono::milliseconds Length) {
    const std::chrono::milliseconds Clamped = std::clamp<std::chrono::milliseconds>(Length, MinLength, MaxLength);
    std::scoped_lock Serial(ActionMutex);
    Actions Out;
    {
        std::scoped_lock Lock(Mutex);
        if (State.Mode == SleepTimerMode::EndOfTrack) {
            Out.StopAfterTrack = false;
        }
        Deadline = Now() + Clamped;
        State = SleepTimerState{.Mode = SleepTimerMode::Duration, .Remaining = Clamped, .Length = Clamped, .bFading = Clamped < FadeLength};
        Settle(Out, true);
    }
    YTM_LOG(LogAudio, Info, "Sleep timer: pause in {} s", CeilSeconds(Clamped));
    Apply(Out);
    Wake.notify_all();
}

void SleepTimer::StartEndOfTrack() {
    std::scoped_lock Serial(ActionMutex);
    Actions Out;
    {
        std::scoped_lock Lock(Mutex);
        State = SleepTimerState{.Mode = SleepTimerMode::EndOfTrack};
        Out.StopAfterTrack = true;
    }
    // TrackRemaining is a hook: called outside the lock, then the state settles.
    const std::optional<std::chrono::milliseconds> Left = H.TrackRemaining ? H.TrackRemaining() : std::nullopt;
    {
        std::scoped_lock Lock(Mutex);
        if (State.Mode == SleepTimerMode::EndOfTrack) {
            State.Remaining = Left.value_or(std::chrono::milliseconds{0});
            State.bFading = Left && *Left < FadeLength;
        }
        Settle(Out, true);
    }
    YTM_LOG(LogAudio, Info, "Sleep timer: stop at the end of the track");
    Apply(Out);
    Wake.notify_all();
}

void SleepTimer::Cancel() {
    std::scoped_lock Serial(ActionMutex);
    Actions Out;
    {
        std::scoped_lock Lock(Mutex);
        if (State.Mode == SleepTimerMode::Off) {
            return;
        }
        if (State.Mode == SleepTimerMode::EndOfTrack) {
            Out.StopAfterTrack = false;
        }
        State = SleepTimerState{};
        Settle(Out, true);
    }
    YTM_LOG(LogAudio, Info, "Sleep timer: off");
    Apply(Out);
    Wake.notify_all();
}

void SleepTimer::OnStoppedAfterTrack() {
    std::scoped_lock Serial(ActionMutex);
    Actions Out;
    {
        std::scoped_lock Lock(Mutex);
        if (State.Mode != SleepTimerMode::EndOfTrack) {
            return; // cancelled meanwhile; the controller's flag was one-shot anyway
        }
        State = SleepTimerState{};
        Out.bEnded = true;
        Settle(Out, true);
    }
    YTM_LOG(LogAudio, Info, "Sleep timer: stopped at the end of the track");
    Apply(Out);
    Wake.notify_all();
}

SleepTimerState SleepTimer::GetState() const {
    std::scoped_lock Lock(Mutex);
    return State;
}

void SleepTimer::Tick() {
    std::scoped_lock Serial(ActionMutex);
    SleepTimerMode Mode = SleepTimerMode::Off;
    {
        std::scoped_lock Lock(Mutex);
        Mode = State.Mode;
    }
    if (Mode == SleepTimerMode::Off) {
        return;
    }
    std::optional<std::chrono::milliseconds> Left;
    if (Mode == SleepTimerMode::EndOfTrack && H.TrackRemaining) {
        Left = H.TrackRemaining();
    }
    Actions Out;
    {
        std::scoped_lock Lock(Mutex);
        if (State.Mode != Mode) {
            return; // changed while TrackRemaining ran; that change published itself
        }
        if (Mode == SleepTimerMode::EndOfTrack) {
            State.Remaining = Left.value_or(std::chrono::milliseconds{0});
            State.bFading = Left && *Left < FadeLength;
        } else {
            Step(Out);
        }
        Settle(Out, false);
    }
    if (Out.bEnded) {
        YTM_LOG(LogAudio, Info, "Sleep timer: time is up, pausing");
    }
    Apply(Out);
}

void SleepTimer::Step(Actions& Out) {
    // Duration mode.
    const auto Left = std::chrono::duration_cast<std::chrono::milliseconds>(Deadline - Now());
    if (Left.count() <= 0) {
        State = SleepTimerState{};
        Out.bPause = true;
        Out.bEnded = true;
        Out.bPublish = true;
        return;
    }
    State.Remaining = Left;
    State.bFading = Left < FadeLength;
}

void SleepTimer::Settle(Actions& Out, const bool bForcePublish) {
    if (bForcePublish) {
        bWake = true; // a new state: the thread re-times its wait (Wake is notified after the hooks)
    }
    // Off (cancelled or fired): full volume again, after the pause in the ended case (the hooks
    // run in order, so the pause lands first and nothing is heard at full volume).
    const float Gain = State.Mode == SleepTimerMode::Off ? 1.0f : State.bFading ? GainFor(State.Remaining) : 1.0f;
    if (std::abs(Gain - LastGain) > 0.001f) {
        LastGain = Gain;
        Out.Gain = Gain;
    }
    const long long Seconds = State.Mode == SleepTimerMode::Off ? -1 : CeilSeconds(State.Remaining);
    if (bForcePublish || Out.bEnded || Seconds != LastPublishedSeconds) {
        Out.bPublish = true;
    }
    if (Out.bPublish) {
        LastPublishedSeconds = Seconds;
    }
    Out.State = State;
}

void SleepTimer::Apply(const Actions& Out) {
    if (Out.StopAfterTrack && H.SetStopAfterTrack) {
        H.SetStopAfterTrack(*Out.StopAfterTrack);
    }
    if (Out.bPause && H.Pause) {
        H.Pause();
    }
    if (Out.Gain && H.SetGain) {
        H.SetGain(*Out.Gain);
    }
    if (Out.bPublish && H.OnChanged) {
        H.OnChanged(Out.State, Out.bEnded);
    }
}

void SleepTimer::Run(std::stop_token Token) {
    while (!Token.stop_requested()) {
        {
            std::unique_lock Lock(Mutex);
            const std::chrono::milliseconds Wait = State.Mode == SleepTimerMode::Off ? std::chrono::milliseconds(60'000)
                                                   : State.bFading                   ? std::chrono::milliseconds(50)
                                                                                     : std::chrono::milliseconds(250);
            Wake.wait_for(Lock, Token, Wait, [this] { return bWake; });
            bWake = false;
        }
        if (Token.stop_requested()) {
            return;
        }
        Tick();
    }
}

} // namespace unsignedhx
