#include "engine/Public/Jam/EngineJamPlayer.h"

#include <chrono>

#include "engine/Public/Playback/PlaybackController.h"

namespace unsignedhx {

namespace {
    double SteadyMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
} // namespace

Track ToEngineTrack(const JamTrack& In) {
    Track Out;
    Out.VideoId = In.VideoId;
    Out.Title = In.Title;
    if (!In.Artist.empty()) {
        Out.Artists.push_back(ArtistRef{.Id = {}, .Name = In.Artist});
    }
    Out.Album.Name = In.Album;
    Out.DurationSeconds = static_cast<int>(In.DurationMs / 1000);
    Out.ThumbnailUrl = In.ThumbnailUrl;
    return Out;
}

JamTrack ToJamTrack(const Track& Song) {
    JamTrack Out;
    Out.VideoId = Song.VideoId;
    Out.Title = Song.Title.empty() ? Song.VideoId : Song.Title;
    for (const ArtistRef& A : Song.Artists) {
        if (!Out.Artist.empty()) {
            Out.Artist += ", ";
        }
        Out.Artist += A.Name;
    }
    Out.Album = Song.Album.Name;
    Out.DurationMs = static_cast<std::int64_t>(Song.DurationSeconds) * 1000;
    // Only https thumbnails on the server's allowlisted hosts survive; send ours and let it decide.
    if (Song.ThumbnailUrl.starts_with("https://")) {
        Out.ThumbnailUrl = Song.ThumbnailUrl;
    }
    return Out;
}

EngineJamPlayer::EngineJamPlayer(PlaybackController& InController, QueueModel& InQueue) : Controller(InController), Queue(InQueue) {}

JamLocalState EngineJamPlayer::GetLocalState() const {
    const PlaybackSnapshot Snap = Controller.GetSnapshot();
    JamLocalState Out;
    if (Snap.Current) {
        Out.VideoId = Snap.Current->Song.VideoId;
    }
    Out.State = Snap.State;
    Out.bLoading = Snap.State == PlayerState::Loading;
    Out.bRateControl = Controller.SupportsRateControl();
    Out.Rate = Controller.GetPlaybackRate();
    Out.LastErrorCode = Snap.LastErrorCode;
    Out.LastErrorVideoId = Snap.LastErrorVideoId;
    Out.PositionMs = Controller.GetLivePosition().count();
    if (!Out.bRateControl && Out.State == PlayerState::Playing) {
        std::scoped_lock Lock(Mutex);
        const double Now = SteadyMs();
        if (Out.PositionMs != LastReportedMs) {
            LastReportedMs = Out.PositionMs;
            LastReportedAtMs = Now;
        } else {
            Out.PositionMs += static_cast<std::int64_t>(Now - LastReportedAtMs);
        }
    }
    return Out;
}

void EngineJamPlayer::Load(const JamTrack& Track, const std::vector<JamTrack>& Upcoming, const std::int64_t StartMs, const bool bStartPaused) {
    {
        std::scoped_lock Lock(Mutex);
        if (!SavedModes) {
            SavedModes = std::make_pair(Queue.IsShuffled(), Queue.GetRepeat());
        }
        LastReportedMs = -1;
    }
    Controller.SetAutoAdvance(false);
    Queue.SetShuffle(false);
    Queue.SetRepeat(RepeatMode::Off);
    std::vector<unsignedhx::Track> Tracks;
    Tracks.push_back(ToEngineTrack(Track));
    for (const JamTrack& Next : Upcoming) {
        Tracks.push_back(ToEngineTrack(Next));
    }
    Queue.SetQueue(Tracks, 0, QueueContext{.Type = QueueContext::Kind::None, .Id = {}, .Title = "Jam", .RadioPlaylistId = {}});
    Controller.LoadCurrent(std::chrono::milliseconds{StartMs}, bStartPaused);
}

void EngineJamPlayer::Play() { Controller.SetPaused(false); }

void EngineJamPlayer::Pause() { Controller.SetPaused(true); }

void EngineJamPlayer::Seek(const std::int64_t PositionMs) {
    {
        std::scoped_lock Lock(Mutex);
        LastReportedMs = -1;
    }
    Controller.Seek(std::chrono::milliseconds{PositionMs});
}

void EngineJamPlayer::SetRate(const double Rate) { Controller.SetPlaybackRate(Rate); }

void EngineJamPlayer::Stop() { Controller.Stop(); }

void EngineJamPlayer::Release() {
    Controller.SetPlaybackRate(1.0);
    Controller.SetAutoAdvance(true);
    std::scoped_lock Lock(Mutex);
    if (SavedModes) {
        Queue.SetShuffle(SavedModes->first);
        Queue.SetRepeat(SavedModes->second);
        SavedModes.reset();
    }
}

} // namespace unsignedhx
