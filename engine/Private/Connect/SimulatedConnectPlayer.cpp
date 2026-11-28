#include "engine/Public/Connect/SimulatedConnectPlayer.h"

#include <algorithm>
#include <chrono>
#include <string>

namespace unsignedhx {

namespace {
    double SteadyMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
} // namespace

void SimulatedConnectPlayer::SettleLocked(const double NowMs) const {
    if (LoadDoneAtMs > 0.0 && NowMs >= LoadDoneAtMs) {
        LoadDoneAtMs = 0.0;
        bLoaded = true;
        AnchorMs = NowMs;
        if (bPlayAfterLoad) {
            bPlaying = true;
            LastStartMs = NowMs;
        }
    }
    // A track that reaches its end stops (no auto-advance in the simulation: tests stay deterministic).
    if (bLoaded && bPlaying && !Queue.empty()) {
        const std::int64_t Dur = Queue[Current].Track.DurationMs;
        if (Dur > 0 && PositionLocked(NowMs) >= Dur) {
            AnchorPos = Dur;
            AnchorMs = NowMs;
            bPlaying = false;
        }
    }
}

std::int64_t SimulatedConnectPlayer::PositionLocked(const double NowMs) const {
    if (!bLoaded) {
        return AnchorPos;
    }
    return AnchorPos + (bPlaying ? static_cast<std::int64_t>(NowMs - AnchorMs) : 0);
}

void SimulatedConnectPlayer::LoadLocked(const std::size_t Index, const std::int64_t Pos, const bool bPlayAfter) {
    Current = Index;
    bLoaded = false;
    bPlaying = false;
    bPlayAfterLoad = bPlayAfter;
    AnchorPos = Pos;
    AnchorMs = SteadyMs();
    LoadDoneAtMs = AnchorMs + std::max(1.0, LoadDelayMs);
    ++Revision;
}

ConnectLocalState SimulatedConnectPlayer::GetLocalState() const {
    std::scoped_lock Lock(Mutex);
    const double Now = SteadyMs();
    SettleLocked(Now);
    ConnectLocalState Out;
    if (!Queue.empty()) {
        Out.Now = Queue[Current].Track;
        Out.DurationMs = Queue[Current].Track.DurationMs;
    }
    Out.State = Queue.empty() ? ConnectPlayState::Idle : LoadDoneAtMs > 0.0 ? ConnectPlayState::Loading : bPlaying ? ConnectPlayState::Playing : bLoaded ? ConnectPlayState::Paused : ConnectPlayState::Idle;
    Out.PositionMs = PositionLocked(Now);
    Out.bShuffle = bShuffle;
    Out.Repeat = Repeat;
    Out.QueueLen = static_cast<int>(Queue.size());
    Out.QueueRevision = Revision;
    return Out;
}

std::vector<ConnectQueueEntry> SimulatedConnectPlayer::GetQueueFromCurrent(const std::size_t Max, int& OutCurrentIndex, int& OutTotal) const {
    std::scoped_lock Lock(Mutex);
    std::vector<ConnectQueueEntry> Out;
    OutCurrentIndex = static_cast<int>(Current);
    OutTotal = static_cast<int>(Queue.size());
    for (std::size_t I = Current; I < Queue.size() && Out.size() < Max; ++I) {
        Out.push_back({.Id = std::to_string(Queue[I].Id), .Track = Queue[I].Track});
    }
    return Out;
}

ConnectQueueContext SimulatedConnectPlayer::GetContext() const {
    std::scoped_lock Lock(Mutex);
    return Context;
}

void SimulatedConnectPlayer::Play() {
    std::scoped_lock Lock(Mutex);
    const double Now = SteadyMs();
    SettleLocked(Now);
    if (Queue.empty()) {
        return;
    }
    if (LoadDoneAtMs > 0.0) {
        bPlayAfterLoad = true;
        return;
    }
    if (!bLoaded) {
        LoadLocked(Current, AnchorPos, true);
        return;
    }
    if (!bPlaying) {
        AnchorPos = PositionLocked(Now);
        AnchorMs = Now;
        bPlaying = true;
        LastStartMs = Now;
        ++Revision;
    }
}

void SimulatedConnectPlayer::Pause() {
    std::scoped_lock Lock(Mutex);
    const double Now = SteadyMs();
    SettleLocked(Now);
    bPlayAfterLoad = false;
    if (bPlaying) {
        AnchorPos = PositionLocked(Now);
        AnchorMs = Now;
        bPlaying = false;
        ++Revision;
    }
}

void SimulatedConnectPlayer::Seek(const std::int64_t PositionMs) {
    std::scoped_lock Lock(Mutex);
    SettleLocked(SteadyMs());
    AnchorPos = std::max<std::int64_t>(0, PositionMs);
    AnchorMs = SteadyMs();
}

void SimulatedConnectPlayer::Next() {
    std::scoped_lock Lock(Mutex);
    if (Current + 1 < Queue.size()) {
        LoadLocked(Current + 1, 0, true);
    } else if (Repeat == ConnectRepeat::All && !Queue.empty()) {
        LoadLocked(0, 0, true);
    }
}

void SimulatedConnectPlayer::Previous() {
    std::scoped_lock Lock(Mutex);
    SettleLocked(SteadyMs());
    if (PositionLocked(SteadyMs()) > 3000 || Current == 0) {
        AnchorPos = 0;
        AnchorMs = SteadyMs();
        return;
    }
    LoadLocked(Current - 1, 0, true);
}

void SimulatedConnectPlayer::SetShuffle(const bool bEnabled) {
    std::scoped_lock Lock(Mutex);
    bShuffle = bEnabled;
    ++Revision;
}

void SimulatedConnectPlayer::SetRepeat(const ConnectRepeat Mode) {
    std::scoped_lock Lock(Mutex);
    Repeat = Mode;
    ++Revision;
}

void SimulatedConnectPlayer::QueueAdd(const std::vector<JamTrack>& Tracks, const bool bNext) {
    std::scoped_lock Lock(Mutex);
    std::vector<Item> Items;
    for (const JamTrack& T : Tracks) {
        Items.push_back({.Id = NextId++, .Track = T});
    }
    const auto At = bNext && !Queue.empty() ? Queue.begin() + static_cast<std::ptrdiff_t>(Current + 1) : Queue.end();
    Queue.insert(At, Items.begin(), Items.end());
    ++Revision;
}

bool SimulatedConnectPlayer::QueueRemove(const std::string& ItemId) {
    std::scoped_lock Lock(Mutex);
    for (std::size_t I = 0; I < Queue.size(); ++I) {
        if (std::to_string(Queue[I].Id) == ItemId && I != Current) {
            Queue.erase(Queue.begin() + static_cast<std::ptrdiff_t>(I));
            if (I < Current) {
                --Current;
            }
            ++Revision;
            return true;
        }
    }
    return false;
}

bool SimulatedConnectPlayer::QueueMove(const std::string& ItemId, const int ToIndex) {
    std::scoped_lock Lock(Mutex);
    for (std::size_t I = 0; I < Queue.size(); ++I) {
        if (std::to_string(Queue[I].Id) == ItemId) {
            if (ToIndex < 0 || static_cast<std::size_t>(ToIndex) >= Queue.size()) {
                return false;
            }
            const std::uint64_t CurrentId = Queue[Current].Id;
            const Item Moved = Queue[I];
            Queue.erase(Queue.begin() + static_cast<std::ptrdiff_t>(I));
            Queue.insert(Queue.begin() + ToIndex, Moved);
            for (std::size_t J = 0; J < Queue.size(); ++J) {
                if (Queue[J].Id == CurrentId) {
                    Current = J;
                }
            }
            ++Revision;
            return true;
        }
    }
    return false;
}

bool SimulatedConnectPlayer::QueueJump(const std::string& ItemId) {
    std::scoped_lock Lock(Mutex);
    for (std::size_t I = 0; I < Queue.size(); ++I) {
        if (std::to_string(Queue[I].Id) == ItemId) {
            LoadLocked(I, 0, true);
            return true;
        }
    }
    return false;
}

void SimulatedConnectPlayer::PlayTracks(const std::vector<JamTrack>& Tracks, const int Index, const ConnectQueueContext& InContext) {
    std::scoped_lock Lock(Mutex);
    Queue.clear();
    for (const JamTrack& T : Tracks) {
        Queue.push_back({.Id = NextId++, .Track = T});
    }
    Context = InContext;
    if (Queue.empty()) {
        bLoaded = bPlaying = false;
        return;
    }
    LoadLocked(static_cast<std::size_t>(std::clamp(Index, 0, static_cast<int>(Queue.size()) - 1)), 0, true);
}

void SimulatedConnectPlayer::PrepareTransfer(const std::vector<JamTrack>& Items, const std::int64_t PositionMs, const bool bShuffleIn, const ConnectRepeat RepeatIn,
                                             const ConnectQueueContext& InContext) {
    std::scoped_lock Lock(Mutex);
    Queue.clear();
    for (const JamTrack& T : Items) {
        Queue.push_back({.Id = NextId++, .Track = T});
    }
    Context = InContext;
    bShuffle = bShuffleIn;
    Repeat = RepeatIn;
    Gain = 1.0f;
    if (!Queue.empty()) {
        LoadLocked(0, PositionMs, false);
    }
}

void SimulatedConnectPlayer::SetFadeGain(const float InGain) {
    std::scoped_lock Lock(Mutex);
    if (InGain < 1.0f && Gain >= 1.0f) {
        FadeStartMs = SteadyMs();
    }
    Gain = std::clamp(InGain, 0.0f, 1.0f);
}

void SimulatedConnectPlayer::StopAfterHandoff() {
    std::scoped_lock Lock(Mutex);
    const double Now = SteadyMs();
    SettleLocked(Now);
    if (bPlaying) {
        AnchorPos = PositionLocked(Now);
        AnchorMs = Now;
    }
    bPlaying = false;
    bPlayAfterLoad = false;
    StoppedMs = Now;
    Gain = 1.0f;
    ++Revision;
}

void SimulatedConnectPlayer::RequestVolume(const int Volume, std::optional<bool>) {
    std::scoped_lock Lock(Mutex);
    RequestedVolume = Volume;
}

void SimulatedConnectPlayer::OnRemoteAuthority(const bool bRemotePlays) {
    std::scoped_lock Lock(Mutex);
    bRemoteAuthority = bRemotePlays;
}

double SimulatedConnectPlayer::GetLastStartLocalMs() const {
    std::scoped_lock Lock(Mutex);
    SettleLocked(SteadyMs());
    return LastStartMs;
}

double SimulatedConnectPlayer::GetFadeStartLocalMs() const {
    std::scoped_lock Lock(Mutex);
    return FadeStartMs;
}

double SimulatedConnectPlayer::GetStoppedLocalMs() const {
    std::scoped_lock Lock(Mutex);
    return StoppedMs;
}

int SimulatedConnectPlayer::GetRequestedVolume() const {
    std::scoped_lock Lock(Mutex);
    return RequestedVolume;
}

bool SimulatedConnectPlayer::IsRemoteAuthority() const {
    std::scoped_lock Lock(Mutex);
    return bRemoteAuthority;
}

float SimulatedConnectPlayer::GetFadeGain() const {
    std::scoped_lock Lock(Mutex);
    return Gain;
}

} // namespace unsignedhx
