#include "engine/Public/Playback/PlaybackSessionState.h"

#include <algorithm>

namespace unsignedhx {

PlaybackSessionState PlaybackSessionState::FromSnapshot(const PlaybackSnapshot& Snapshot, const bool bHasNext, const bool bLiked) {
    PlaybackSessionState Out;
    Out.Raw = Snapshot.State;
    if (!Snapshot.Current || Snapshot.Current->Song.VideoId.empty()) {
        return Out; // Closed: nothing loaded
    }
    const Track& Song = Snapshot.Current->Song;
    Out.VideoId = Song.VideoId;
    Out.ItemId = Snapshot.Current->ItemId;
    Out.Title = Song.Title;
    for (const ArtistRef& Credit : Song.Artists) {
        if (Credit.Name.empty()) {
            continue;
        }
        if (!Out.Artist.empty()) {
            Out.Artist += ", ";
        }
        Out.Artist += Credit.Name;
    }
    Out.Album = Song.Album.Name;
    Out.ArtworkUrl = Song.ThumbnailUrl;
    // The snapshot's length is 0 until the stream is open; the track's own length fills in.
    const std::int64_t Duration = Snapshot.Duration.count() > 0 ? Snapshot.Duration.count() : static_cast<std::int64_t>(Song.DurationSeconds) * 1000;
    Out.DurationMs = std::max<std::int64_t>(0, Duration);
    const std::int64_t Position = std::max<std::int64_t>(0, Snapshot.Position.count());
    Out.PositionMs = Out.DurationMs > 0 ? std::min(Position, Out.DurationMs) : Position;
    Out.bLiked = bLiked;
    Out.bHasNext = bHasNext;
    Out.Error = Snapshot.LastError;
    switch (Snapshot.State) {
        case PlayerState::Playing: Out.PlaybackStatus = Status::Playing; break;
        case PlayerState::Paused: Out.PlaybackStatus = Status::Paused; break;
        case PlayerState::Loading:
        case PlayerState::Buffering: Out.PlaybackStatus = Status::Changing; break;
        case PlayerState::Idle:
        case PlayerState::Ended:
        case PlayerState::Error: Out.PlaybackStatus = Status::Stopped; break; // as MediaSessionState: idle with a queue, ended, error
    }
    return Out;
}

} // namespace unsignedhx
