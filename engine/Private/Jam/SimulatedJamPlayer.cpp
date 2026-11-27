#include "engine/Public/Jam/SimulatedJamPlayer.h"

#include <algorithm>
#include <chrono>

namespace unsignedhx {

SimulatedJamPlayer::SimulatedJamPlayer(std::function<double()> InNow) : Now(std::move(InNow)) {
    if (!Now) {
        Now = [] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    }
    LastAt = Now();
}

void SimulatedJamPlayer::Advance() const {
    const double T = Now();
    if (State == PlayerState::Loading && T >= LoadDoneAt) {
        State = bPlayAfterLoad ? PlayerState::Playing : PlayerState::Paused;
        LastAt = LoadDoneAt;
    }
    if (State == PlayerState::Playing) {
        const double From = std::max(LastAt, FrozenUntil);
        if (T > From) {
            PositionMs += (T - From) * Rate * (1.0 + SkewPpm / 1e6);
        }
        if (DurationMs > 0 && PositionMs >= static_cast<double>(DurationMs)) {
            PositionMs = static_cast<double>(DurationMs);
            State = PlayerState::Ended;
        }
    }
    LastAt = T;
}

JamLocalState SimulatedJamPlayer::GetLocalState() const {
    std::scoped_lock Lock(Mutex);
    Advance();
    JamLocalState Out;
    Out.VideoId = VideoId;
    Out.State = State;
    Out.PositionMs = static_cast<std::int64_t>(PositionMs);
    Out.bLoading = State == PlayerState::Loading;
    Out.bRateControl = bRateControl;
    Out.Rate = Rate;
    Out.LastErrorCode = LastError;
    Out.LastErrorVideoId = LastErrorVideo;
    return Out;
}

void SimulatedJamPlayer::Load(const JamTrack& Track, const std::vector<JamTrack>& Upcoming, const std::int64_t StartMs, const bool bStartPaused) {
    std::scoped_lock Lock(Mutex);
    Advance();
    ++Loads;
    VideoId = Track.VideoId;
    DurationMs = Track.DurationMs;
    PositionMs = static_cast<double>(std::max<std::int64_t>(0, StartMs));
    LastUpcoming.clear();
    for (const JamTrack& U : Upcoming) {
        LastUpcoming.push_back(U.VideoId);
    }
    if (Unavailable.contains(Track.VideoId)) {
        State = PlayerState::Idle;
        LastError = ErrorCode::RegionRestricted;
        LastErrorVideo = Track.VideoId;
        return;
    }
    LastError = ErrorCode::None;
    LastErrorVideo.clear();
    State = PlayerState::Loading;
    LoadDoneAt = Now() + LoadLatency;
    bPlayAfterLoad = !bStartPaused;
}

void SimulatedJamPlayer::Play() {
    std::scoped_lock Lock(Mutex);
    Advance();
    if (State == PlayerState::Loading) {
        bPlayAfterLoad = true;
    } else if (State == PlayerState::Paused) {
        State = PlayerState::Playing;
    }
}

void SimulatedJamPlayer::Pause() {
    std::scoped_lock Lock(Mutex);
    Advance();
    if (State == PlayerState::Loading) {
        bPlayAfterLoad = false;
    } else if (State == PlayerState::Playing) {
        State = PlayerState::Paused;
    }
}

void SimulatedJamPlayer::Seek(const std::int64_t Position) {
    std::scoped_lock Lock(Mutex);
    Advance();
    ++Seeks;
    PositionMs = static_cast<double>(std::max<std::int64_t>(0, Position));
    if (State == PlayerState::Ended) {
        State = PlayerState::Playing;
    }
    FrozenUntil = Now() + SeekLatency;
}

void SimulatedJamPlayer::SetRate(const double InRate) {
    std::scoped_lock Lock(Mutex);
    Advance();
    Rate = bRateControl ? std::clamp(InRate, 0.9, 1.1) : 1.0;
}

void SimulatedJamPlayer::Stop() {
    std::scoped_lock Lock(Mutex);
    State = PlayerState::Idle;
    VideoId.clear();
    PositionMs = 0.0;
}

void SimulatedJamPlayer::Release() {
    std::scoped_lock Lock(Mutex);
    Rate = 1.0;
}

void SimulatedJamPlayer::SetLoadLatencyMs(const double Ms) {
    std::scoped_lock Lock(Mutex);
    LoadLatency = Ms;
}

void SimulatedJamPlayer::SetSeekLatencyMs(const double Ms) {
    std::scoped_lock Lock(Mutex);
    SeekLatency = Ms;
}

void SimulatedJamPlayer::SetClockSkewPpm(const double Ppm) {
    std::scoped_lock Lock(Mutex);
    Advance();
    SkewPpm = Ppm;
}

void SimulatedJamPlayer::MarkUnavailable(const std::string& Id) {
    std::scoped_lock Lock(Mutex);
    Unavailable.insert(Id);
}

void SimulatedJamPlayer::NudgeMs(const double DeltaMs) {
    std::scoped_lock Lock(Mutex);
    Advance();
    PositionMs = std::max(0.0, PositionMs + DeltaMs);
}

int SimulatedJamPlayer::GetLoadCount() const {
    std::scoped_lock Lock(Mutex);
    return Loads;
}

int SimulatedJamPlayer::GetSeekCount() const {
    std::scoped_lock Lock(Mutex);
    return Seeks;
}

std::vector<std::string> SimulatedJamPlayer::GetLastUpcoming() const {
    std::scoped_lock Lock(Mutex);
    return LastUpcoming;
}

void SimulatedJamPlayer::SetRateControl(const bool bEnabled) {
    std::scoped_lock Lock(Mutex);
    bRateControl = bEnabled;
    if (!bEnabled) {
        Rate = 1.0;
    }
}

} // namespace unsignedhx
