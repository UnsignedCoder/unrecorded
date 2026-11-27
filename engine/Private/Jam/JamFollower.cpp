#include "engine/Public/Jam/JamFollower.h"

#include <cmath>

namespace unsignedhx {

namespace {
    bool SamePlayback(const JamPlayback& A, const JamPlayback& B) {
        return A.Status == B.Status && A.ItemId == B.ItemId && A.PosMs == B.PosMs && A.AtServerMs == B.AtServerMs;
    }

    bool IsRegionError(const ErrorCode Code) { return Code == ErrorCode::Unplayable || Code == ErrorCode::RegionRestricted; }

    /** Within this, a paused player is "at" the scheduled position (no seek needed). */
    constexpr double PositionToleranceMs = 50.0;
} // namespace

JamFollower::JamFollower(const DriftConfig Config) : Drift(Config) {}

void JamFollower::Reset() {
    LoadedItemId.clear();
    LoadAttempts = 0;
    UnavailableItemId.clear();
    bHasApplied = false;
    bStartDone = false;
    SkipSentForItemId.clear();
    Drift.Reset();
    Status = {};
}

JamFollowOutput JamFollower::Tick(const JamFollowInput& In, IJamPlayer* Player) {
    JamFollowOutput Out;
    const JamLocalState L = Player ? Player->GetLocalState() : JamLocalState{};
    Status.bHardSeekOnly = Player && !L.bRateControl;
    Status.Rate = L.Rate;
    Drift.SetHardSeekOnly(Status.bHardSeekOnly);
    if (!In.Room) {
        Status.State = JamSyncState::Idle;
        return Out;
    }
    const JamRoomState& Room = *In.Room;

    // Disconnected too long, or the room copy is known to be stale: hold still, no corrections.
    if ((!In.bConnected && In.DisconnectedForMs > OpenLoopMs) || In.bAwaitingSnapshot) {
        if (Player && std::abs(L.Rate - 1.0) > 1e-9) {
            Player->SetRate(1.0);
        }
        Status.State = JamSyncState::Resyncing;
        return Out;
    }

    // Host: an idle room with something queued starts playing.
    if (In.bIsHost && In.bConnected && !Room.NowPlaying && !Room.Queue.empty() && Room.Playback.Status == JamPlaybackStatus::Stopped
        && In.LocalNowMs - LastAutoPlayLocalMs > 3000.0) {
        Out.bSendPlay = true;
        LastAutoPlayLocalMs = In.LocalNowMs;
    }

    const JamPlayback& Pb = Room.Playback;
    if (!Room.NowPlaying || Pb.Status == JamPlaybackStatus::Stopped || Pb.ItemId != Room.NowPlaying->ItemId) {
        if (Player && !LoadedItemId.empty()) {
            Player->Stop();
        }
        LoadedItemId.clear();
        bHasApplied = false;
        Status.State = JamSyncState::Idle;
        Status.DriftMs = 0.0;
        return Out;
    }
    const JamQueueItem& Item = *Room.NowPlaying;
    const std::int64_t Duration = Item.Track.DurationMs;
    const std::int64_t Lead = In.TransitionLeadMs > 0 ? In.TransitionLeadMs : 750;

    if (!bHasApplied || !SamePlayback(Pb, AppliedPlayback)) {
        AppliedPlayback = Pb;
        bHasApplied = true;
        bStartDone = false;
        Drift.Reset();
    }
    const bool bPlaying = Pb.Status == JamPlaybackStatus::Playing;
    const bool bFutureStart = bPlaying && In.ServerNowMs < static_cast<double>(Pb.AtServerMs);
    const double StartLocal = static_cast<double>(Pb.AtServerMs) - In.OffsetMs;
    const std::int64_t RoomNow = Pb.PositionAt(static_cast<std::int64_t>(std::llround(In.ServerNowMs)), Duration);

    // Host auto-advance: ask for the skip one lead before the end, so the next track starts as
    // this one ends. An empty queue waits for the real end (the room then stops).
    const auto HostAdvance = [&](const std::int64_t PositionMs, const bool bEnded) {
        if (!In.bIsHost || !In.bConnected || !bPlaying || bFutureStart || SkipSentForItemId == Item.ItemId) {
            return;
        }
        const bool bNearEnd = Duration > 0 && !Room.Queue.empty() && PositionMs >= Duration - (Lead + 100);
        if (bNearEnd || bEnded) {
            Out.SkipFromItemId = Item.ItemId;
            SkipSentForItemId = Item.ItemId;
        }
    };

    if (UnavailableItemId == Item.ItemId) {
        Status.State = JamSyncState::Unavailable;
        Status.bUnavailableHere = true;
        HostAdvance(RoomNow, Duration > 0 && RoomNow >= Duration);
        return Out;
    }
    Status.bUnavailableHere = false;

    if (!Player) {
        Status.State = bFutureStart ? JamSyncState::Waiting : JamSyncState::InSync;
        HostAdvance(RoomNow, Duration > 0 && RoomNow >= Duration);
        return Out;
    }

    // --- The room's item, loaded locally ---
    if (LoadedItemId != Item.ItemId) {
        // A transition while the old track still plays: load just ahead of the start, not now.
        if (bFutureStart && !LoadedItemId.empty() && L.State == PlayerState::Playing && In.LocalNowMs < StartLocal - LoadAheadMs) {
            Out.WakeAtLocalMs = StartLocal - LoadAheadMs;
            Status.State = JamSyncState::Waiting;
            return Out;
        }
        std::vector<JamTrack> Upcoming;
        for (std::size_t I = 0; I < Room.Queue.size() && I < 2; ++I) {
            Upcoming.push_back(Room.Queue[I].Track);
        }
        Player->Load(Item.Track, Upcoming, bFutureStart ? Pb.PosMs : RoomNow, !bPlaying || bFutureStart);
        LoadedItemId = Item.ItemId;
        LoadRequestedLocalMs = In.LocalNowMs;
        LoadAttempts = 1;
        bStartDone = false;
        Drift.Reset();
        Status.State = JamSyncState::Loading;
        if (bFutureStart) {
            Out.WakeAtLocalMs = StartLocal;
        }
        return Out;
    }

    const bool bLocalMatches = L.VideoId == Item.Track.VideoId;
    if (bLocalMatches && !L.bLoading && L.LastErrorVideoId == Item.Track.VideoId && L.LastErrorCode != ErrorCode::None
        && (L.State == PlayerState::Idle || L.State == PlayerState::Error)) {
        if (IsRegionError(L.LastErrorCode)) {
            // 10.6.6: mute locally (nothing plays), say so, keep following the room.
            UnavailableItemId = Item.ItemId;
            Status.State = JamSyncState::Unavailable;
            Status.bUnavailableHere = true;
            return Out;
        }
        if (In.LocalNowMs - LoadRequestedLocalMs > LoadRetryMs && LoadAttempts < 3) {
            LoadedItemId.clear(); // reload on the next tick
            ++LoadAttempts;
        }
        Status.State = JamSyncState::Loading;
        return Out;
    }
    if (!bLocalMatches) {
        if (!L.bLoading && In.LocalNowMs - LoadRequestedLocalMs > 1000.0) {
            LoadedItemId.clear(); // something else took over local playback: the room decides
        }
        Status.State = JamSyncState::Loading;
        return Out;
    }
    if (L.bLoading || L.State == PlayerState::Loading) {
        Status.State = JamSyncState::Loading;
        if (bFutureStart) {
            Out.WakeAtLocalMs = StartLocal;
        }
        return Out;
    }

    const double LocalPos = static_cast<double>(L.PositionMs);
    if (!bPlaying) {
        // Paused room: pause here at its position.
        if (L.State == PlayerState::Playing) {
            Player->Pause();
        }
        if (!bStartDone) {
            bStartDone = true;
            if (std::abs(LocalPos - static_cast<double>(Pb.PosMs)) > Drift.GetConfig().HardSeekMs) {
                Player->Seek(Pb.PosMs);
            }
        }
        Status.State = JamSyncState::InSync;
        Status.DriftMs = 0.0;
        return Out;
    }

    if (bFutureStart) {
        // 10.6.5: loaded and parked at the start position; play exactly at at_server_ms.
        if (L.State != PlayerState::Playing && std::abs(LocalPos - static_cast<double>(Pb.PosMs)) > PositionToleranceMs) {
            Player->Seek(Pb.PosMs);
        }
        Out.WakeAtLocalMs = StartLocal;
        Status.State = JamSyncState::Waiting;
        return Out;
    }

    if (!bStartDone) {
        bStartDone = true;
        const double Expected = static_cast<double>(RoomNow);
        if (L.State != PlayerState::Playing) {
            if (std::abs(LocalPos - Expected) > PositionToleranceMs) {
                Player->Seek(static_cast<std::int64_t>(std::llround(Expected + (In.bIsHost ? 0.0 : Drift.GetSeekLeadMs()))));
            }
            Player->Play();
        } else if (std::abs(LocalPos - Expected) > Drift.GetConfig().DeadbandMs) {
            Player->Seek(static_cast<std::int64_t>(std::llround(Expected + (In.bIsHost ? 0.0 : Drift.GetSeekLeadMs()))));
        }
        Drift.Reset();
        Status.State = JamSyncState::InSync;
        Status.DriftMs = 0.0;
        return Out;
    }

    if (L.State == PlayerState::Paused) {
        Player->Play(); // the room plays: a local pause doesn't stick (the room decides)
    }

    if (In.bIsHost) {
        // The host is the clock: no drift correction, only the auto-advance.
        HostAdvance(L.PositionMs, L.State == PlayerState::Ended);
        Status.State = In.bConnected ? JamSyncState::InSync : JamSyncState::OpenLoop;
        Status.DriftMs = 0.0;
        return Out;
    }

    if (L.State != PlayerState::Playing) {
        Status.State = L.State == PlayerState::Ended ? JamSyncState::InSync : JamSyncState::Loading;
        return Out;
    }

    // Guest: the host's pulse when it is fresh and about this epoch, else the room's schedule.
    double Target = static_cast<double>(RoomNow);
    if (In.Playhead && In.Playhead->ItemId == Item.ItemId && In.Playhead->bPlaying && In.LocalNowMs - In.Playhead->ReceivedLocalMs < PulseFreshMs
        && In.Playhead->SampledAtServerMs >= Pb.AtServerMs) {
        Target = static_cast<double>(In.Playhead->PosMs) + (In.ServerNowMs - static_cast<double>(In.Playhead->SampledAtServerMs));
    }
    if (Duration > 0 && Target >= static_cast<double>(Duration) - 200.0) {
        Status.State = In.bConnected ? JamSyncState::InSync : JamSyncState::OpenLoop;
        return Out; // the end of the track: nothing worth correcting
    }
    const DriftDecision D = Drift.Update(LocalPos - Target, Target, In.LocalNowMs, L.Rate);
    switch (D.Action) {
        case DriftDecision::Kind::None:
            break;
        case DriftDecision::Kind::SetRate:
            Player->SetRate(D.Rate);
            Status.Rate = D.Rate;
            break;
        case DriftDecision::Kind::Seek:
            if (std::abs(L.Rate - 1.0) > 1e-9) {
                Player->SetRate(1.0);
            }
            Player->Seek(D.SeekToMs);
            Status.Rate = 1.0;
            break;
    }
    Status.DriftMs = D.SmoothedDriftMs;
    switch (D.State) {
        case DriftState::InSync: Status.State = JamSyncState::InSync; break;
        case DriftState::Correcting: Status.State = JamSyncState::Correcting; break;
        case DriftState::Seeking: Status.State = JamSyncState::Seeking; break;
    }
    if (!In.bConnected) {
        Status.State = JamSyncState::OpenLoop;
    }
    return Out;
}

} // namespace unsignedhx
