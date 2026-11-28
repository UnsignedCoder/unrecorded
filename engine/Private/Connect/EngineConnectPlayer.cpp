#include "engine/Public/Connect/EngineConnectPlayer.h"

#include <algorithm>
#include <charconv>
#include <string>

#include "engine/Public/Jam/EngineJamPlayer.h"
#include "engine/Public/Playback/PlaybackController.h"

namespace unsignedhx {

ConnectQueueContext ToConnectContext(const QueueContext& C) {
    ConnectQueueContext Out;
    switch (C.Type) {
        case QueueContext::Kind::None: Out.Kind = "none"; break;
        case QueueContext::Kind::Playlist: Out.Kind = "playlist"; break;
        case QueueContext::Kind::Album: Out.Kind = "album"; break;
        case QueueContext::Kind::Artist: Out.Kind = "artist"; break;
        case QueueContext::Kind::Radio: Out.Kind = "radio"; break;
        case QueueContext::Kind::Search: Out.Kind = "search"; break;
        case QueueContext::Kind::Single: Out.Kind = "single"; break;
    }
    Out.Id = C.Id;
    Out.Title = C.Title;
    Out.Radio = C.RadioPlaylistId;
    return Out;
}

QueueContext FromConnectContext(const ConnectQueueContext& C) {
    QueueContext Out;
    if (C.Kind == "playlist") Out.Type = QueueContext::Kind::Playlist;
    else if (C.Kind == "album") Out.Type = QueueContext::Kind::Album;
    else if (C.Kind == "artist") Out.Type = QueueContext::Kind::Artist;
    else if (C.Kind == "radio") Out.Type = QueueContext::Kind::Radio;
    else if (C.Kind == "search") Out.Type = QueueContext::Kind::Search;
    else if (C.Kind == "single") Out.Type = QueueContext::Kind::Single;
    Out.Id = C.Id;
    Out.Title = C.Title;
    Out.RadioPlaylistId = C.Radio;
    return Out;
}

EngineConnectPlayer::EngineConnectPlayer(PlaybackController& InController, QueueModel& InQueue) : Controller(InController), Queue(InQueue) {}

void EngineConnectPlayer::SetVolumeHandler(std::function<void(int, std::optional<bool>)> Handler) {
    std::scoped_lock Lock(Mutex);
    VolumeHandler = std::move(Handler);
}

void EngineConnectPlayer::SetRemoteAuthorityHandler(std::function<void(bool)> Handler) {
    std::scoped_lock Lock(Mutex);
    RemoteHandler = std::move(Handler);
}

ConnectLocalState EngineConnectPlayer::GetLocalState() const {
    const PlaybackSnapshot Snap = Controller.GetSnapshot();
    ConnectLocalState Out;
    if (Snap.Current) {
        Out.Now = ToJamTrack(Snap.Current->Song);
    }
    switch (Snap.State) {
        case PlayerState::Idle:
        case PlayerState::Ended:
        case PlayerState::Error: Out.State = ConnectPlayState::Idle; break;
        case PlayerState::Loading:
        case PlayerState::Buffering: Out.State = ConnectPlayState::Loading; break;
        case PlayerState::Playing: Out.State = ConnectPlayState::Playing; break;
        case PlayerState::Paused: Out.State = ConnectPlayState::Paused; break;
    }
    Out.PositionMs = Controller.GetLivePosition().count();
    Out.DurationMs = Snap.Duration.count() > 0 ? Snap.Duration.count() : (Out.Now ? Out.Now->DurationMs : 0);
    Out.bShuffle = Queue.IsShuffled();
    switch (Queue.GetRepeat()) {
        case RepeatMode::Off: Out.Repeat = ConnectRepeat::Off; break;
        case RepeatMode::All: Out.Repeat = ConnectRepeat::All; break;
        case RepeatMode::One: Out.Repeat = ConnectRepeat::One; break;
    }
    Out.QueueLen = static_cast<int>(std::min<std::size_t>(Queue.GetItems().size(), 100000));
    Out.QueueRevision = Queue.GetRevision();
    return Out;
}

std::vector<ConnectQueueEntry> EngineConnectPlayer::GetQueueFromCurrent(const std::size_t Max, int& OutCurrentIndex, int& OutTotal) const {
    const std::vector<QueueItem> Items = Queue.GetItems();
    const std::size_t Current = Queue.GetCurrentIndex();
    OutCurrentIndex = static_cast<int>(std::min<std::size_t>(Current, 100000));
    OutTotal = static_cast<int>(std::min<std::size_t>(Items.size(), 100000));
    std::vector<ConnectQueueEntry> Out;
    for (std::size_t I = Current; I < Items.size() && Out.size() < Max; ++I) {
        Out.push_back({.Id = std::to_string(Items[I].ItemId), .Track = ToJamTrack(Items[I].Song)});
    }
    return Out;
}

ConnectQueueContext EngineConnectPlayer::GetContext() const { return ToConnectContext(Queue.GetContext()); }

void EngineConnectPlayer::Play() {
    const PlaybackSnapshot Snap = Controller.GetSnapshot();
    if (Snap.State == PlayerState::Idle || Snap.State == PlayerState::Ended || Snap.State == PlayerState::Error) {
        Controller.PlayCurrent();
        return;
    }
    Controller.SetPaused(false);
}

void EngineConnectPlayer::Pause() { Controller.SetPaused(true); }

void EngineConnectPlayer::Seek(const std::int64_t PositionMs) { Controller.Seek(std::chrono::milliseconds{PositionMs}); }

void EngineConnectPlayer::Next() { Controller.Next(); }

void EngineConnectPlayer::Previous() { Controller.Previous(); }

void EngineConnectPlayer::SetShuffle(const bool bEnabled) { Queue.SetShuffle(bEnabled); }

void EngineConnectPlayer::SetRepeat(const ConnectRepeat Mode) {
    switch (Mode) {
        case ConnectRepeat::Off: Queue.SetRepeat(RepeatMode::Off); break;
        case ConnectRepeat::All: Queue.SetRepeat(RepeatMode::All); break;
        case ConnectRepeat::One: Queue.SetRepeat(RepeatMode::One); break;
    }
}

void EngineConnectPlayer::QueueAdd(const std::vector<JamTrack>& Tracks, const bool bNext) {
    std::vector<Track> Songs;
    for (const JamTrack& T : Tracks) {
        Songs.push_back(ToEngineTrack(T));
    }
    if (bNext) {
        Queue.PlayNext(Songs, "connect");
    } else {
        Queue.AddToQueue(Songs, "connect");
    }
}

std::optional<std::size_t> EngineConnectPlayer::IndexOf(const std::string& ItemId) const {
    std::uint64_t Id = 0;
    const auto [End, Ec] = std::from_chars(ItemId.data(), ItemId.data() + ItemId.size(), Id);
    if (Ec != std::errc{} || End != ItemId.data() + ItemId.size()) {
        return std::nullopt;
    }
    const std::vector<QueueItem> Items = Queue.GetItems();
    for (std::size_t I = 0; I < Items.size(); ++I) {
        if (Items[I].ItemId == Id) {
            return I;
        }
    }
    return std::nullopt;
}

bool EngineConnectPlayer::QueueRemove(const std::string& ItemId) {
    const std::optional<std::size_t> Index = IndexOf(ItemId);
    if (!Index || *Index == Queue.GetCurrentIndex()) {
        return false;
    }
    return Queue.Remove(*Index);
}

bool EngineConnectPlayer::QueueMove(const std::string& ItemId, const int ToIndex) {
    const std::optional<std::size_t> Index = IndexOf(ItemId);
    if (!Index || ToIndex < 0) {
        return false;
    }
    return Queue.Move(*Index, static_cast<std::size_t>(ToIndex));
}

bool EngineConnectPlayer::QueueJump(const std::string& ItemId) {
    const std::optional<std::size_t> Index = IndexOf(ItemId);
    if (!Index) {
        return false;
    }
    Controller.PlayIndex(*Index);
    return true;
}

void EngineConnectPlayer::PlayTracks(const std::vector<JamTrack>& Tracks, const int Index, const ConnectQueueContext& Context) {
    std::vector<Track> Songs;
    for (const JamTrack& T : Tracks) {
        Songs.push_back(ToEngineTrack(T));
    }
    if (Songs.empty()) {
        return;
    }
    Queue.SetQueue(Songs, static_cast<std::size_t>(std::clamp(Index, 0, static_cast<int>(Songs.size()) - 1)), FromConnectContext(Context));
    Controller.PlayCurrent();
}

void EngineConnectPlayer::PrepareTransfer(const std::vector<JamTrack>& Items, const std::int64_t PositionMs, const bool bShuffle, const ConnectRepeat Repeat,
                                          const ConnectQueueContext& Context) {
    std::vector<Track> Songs;
    for (const JamTrack& T : Items) {
        Songs.push_back(ToEngineTrack(T));
    }
    if (Songs.empty()) {
        return;
    }
    Controller.SetFadeGain(1.0f);
    // The sender's play order arrives as is; the flag is kept so "shuffle" stays on for what this
    // device's own session adds later (a radio continuation).
    Queue.SetQueue(Songs, 0, FromConnectContext(Context));
    if (bShuffle != Queue.IsShuffled()) {
        Queue.SetShuffle(bShuffle);
    }
    SetRepeat(Repeat);
    Controller.LoadCurrent(std::chrono::milliseconds{std::max<std::int64_t>(0, PositionMs)}, true);
}

void EngineConnectPlayer::SetFadeGain(const float Gain) { Controller.SetFadeGain(Gain); }

void EngineConnectPlayer::StopAfterHandoff() {
    Controller.SetPaused(true);
    Controller.SetFadeGain(1.0f);
}

void EngineConnectPlayer::RequestVolume(const int Volume, const std::optional<bool> bMuted) {
    std::function<void(int, std::optional<bool>)> Handler;
    {
        std::scoped_lock Lock(Mutex);
        Handler = VolumeHandler;
    }
    if (Handler) {
        Handler(std::clamp(Volume, 0, 100), bMuted);
    }
}

void EngineConnectPlayer::OnRemoteAuthority(const bool bRemotePlays) {
    std::function<void(bool)> Handler;
    {
        std::scoped_lock Lock(Mutex);
        Handler = RemoteHandler;
    }
    if (Handler) {
        Handler(bRemotePlays);
    }
}

} // namespace unsignedhx
