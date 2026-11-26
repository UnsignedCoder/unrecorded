#include "engine/Public/Mcp/EngineToolHost.h"

#include <future>

#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Audio/Player.h"

namespace unsignedhx {

ToolQueueState EngineToolHost::GetQueue() const {
    QueueModel& Q = Owner.Queue();
    // Items, index and revision come from separate locked reads; retry until a read wasn't torn.
    for (int Attempt = 0; Attempt < 5; ++Attempt) {
        const std::uint64_t Before = Q.GetRevision();
        ToolQueueState Out;
        for (const QueueItem& I : Q.GetItems()) {
            Out.Items.push_back({I.ItemId, I.Song, I.Source});
        }
        Out.CurrentIndex = Out.Items.empty() ? 0 : std::min(Q.GetCurrentIndex(), Out.Items.size() - 1);
        Out.Revision = Q.GetRevision();
        if (Out.Revision == Before) {
            return Out;
        }
    }
    ToolQueueState Out;
    Out.Revision = Q.GetRevision();
    return Out; // the queue is churning; an empty view with a revision makes any write fail cleanly
}

ToolNowPlaying EngineToolHost::GetNowPlaying() const {
    const PlaybackSnapshot S = Owner.Playback().GetSnapshot();
    ToolNowPlaying Out;
    if (S.Current) {
        Out.bHasTrack = true;
        Out.Song = S.Current->Song;
    }
    switch (S.State) {
    case PlayerState::Playing: Out.State = "playing"; break;
    case PlayerState::Paused: Out.State = "paused"; break;
    case PlayerState::Loading:
    case PlayerState::Buffering: Out.State = "loading"; break;
    case PlayerState::Idle:
    case PlayerState::Ended:
    case PlayerState::Error: Out.State = "stopped"; break;
    }
    Out.PositionMs = S.Position.count();
    Out.DurationMs = S.Duration.count();
    return Out;
}

ToolLibraryCounts EngineToolHost::GetLibraryCounts() const {
    ToolLibraryCounts Out;
    const std::shared_ptr<const LibrarySnapshot> Library = Owner.GetLibrary();
    if (!Library) {
        return Out;
    }
    Out.bAvailable = true;
    for (const Playlist& P : Library->Playlists) {
        if (P.Id == "LM") {
            Out.LikedSongs = P.TrackCount > 0 ? P.TrackCount : static_cast<int>(P.Tracks.size());
            continue;
        }
        ++Out.Playlists;
        Out.PlaylistNames.push_back(P.Title);
    }
    Out.Albums = static_cast<int>(Library->Albums.size());
    Out.Artists = static_cast<int>(Library->Artists.size());
    Out.Subscriptions = static_cast<int>(Library->Subscriptions.size());
    return Out;
}

std::vector<PlayRecord> EngineToolHost::GetRecentPlays(const int Limit) const {
    auto Done = std::make_shared<std::promise<std::vector<PlayRecord>>>();
    auto Future = Done->get_future();
    Owner.GetListeningHistory(Limit, [Done](Result<std::vector<PlayRecord>> Plays) { Done->set_value(Plays ? std::move(*Plays) : std::vector<PlayRecord>{}); });
    if (Future.wait_for(std::chrono::seconds(10)) != std::future_status::ready) {
        return {};
    }
    return Future.get();
}

Result<std::pair<std::vector<Track>, std::vector<ToolArtist>>> EngineToolHost::Search(const std::string& Query, const std::stop_token Cancel) {
    Result<Pages::SearchResults> Found = Owner.Music().Search(Query, {}, Cancel);
    if (!Found) {
        return std::unexpected(Found.error());
    }
    std::pair<std::vector<Track>, std::vector<ToolArtist>> Out;
    const auto TakeCard = [&](const Card& C) {
        if (C.Kind == ItemKind::Artist && !C.BrowseId.empty()) {
            Out.second.push_back({C.BrowseId, C.Title});
        }
    };
    if (Found->TopResult) {
        TakeCard(*Found->TopResult);
    }
    for (const Shelf& S : Found->Page.Shelves) {
        for (const Track& T : S.Tracks) {
            Out.first.push_back(T);
        }
        for (const Card& C : S.Cards) {
            TakeCard(C);
        }
    }
    return Out;
}

Result<std::vector<ToolArtist>> EngineToolHost::GetRelatedArtists(const std::string& ChannelId, const std::stop_token Cancel) {
    Result<Artist> Page = Owner.Music().GetArtist(ChannelId, Cancel);
    if (!Page) {
        return std::unexpected(Page.error());
    }
    std::vector<ToolArtist> Out;
    for (const Shelf& S : Page->Shelves) {
        for (const Card& C : S.Cards) {
            if (C.Kind == ItemKind::Artist && !C.BrowseId.empty() && C.BrowseId != ChannelId) {
                Out.push_back({C.BrowseId, C.Title});
            }
        }
    }
    return Out;
}

Result<std::vector<Track>> EngineToolHost::GetArtistTopSongs(const std::string& ChannelId, const std::stop_token Cancel) {
    Result<Artist> Page = Owner.Music().GetArtist(ChannelId, Cancel);
    if (!Page) {
        return std::unexpected(Page.error());
    }
    for (const Shelf& S : Page->Shelves) {
        if (!S.Tracks.empty()) {
            return S.Tracks; // the songs shelf comes first on an artist page
        }
    }
    return std::vector<Track>{};
}

Result<std::vector<Track>> EngineToolHost::ResolveTracks(const std::vector<std::string>& VideoIds, const std::stop_token Cancel) {
    return Owner.Music().GetQueueTracks(VideoIds, Cancel);
}

Result<std::vector<std::uint64_t>> EngineToolHost::InsertUpcoming(const std::vector<Track>& Tracks, const std::size_t Offset, const std::string& Source,
                                                                  const std::uint64_t ExpectedRevision) {
    return Owner.Queue().InsertUpcoming(Tracks, Offset, Source, ExpectedRevision);
}

Result<void> EngineToolHost::ReplaceUpcoming(const std::vector<Track>& Tracks, const std::string& Source, const std::uint64_t ExpectedRevision) {
    return Owner.Queue().ReplaceUpcoming(Tracks, Source, ExpectedRevision);
}

std::size_t EngineToolHost::RemoveItems(const std::vector<std::uint64_t>& ItemIds) { return Owner.Queue().RemoveItems(ItemIds); }

nlohmann::json EngineToolHost::SnapshotQueue() const { return Owner.Queue().ToJson(); }

Result<void> EngineToolHost::RestoreQueue(const nlohmann::json& Snapshot) { return Owner.Queue().FromJson(Snapshot); }

Result<void> EngineToolHost::Playback(const ToolPlaybackAction Action) {
    PlaybackController& P = Owner.Playback();
    const PlayerState State = P.GetSnapshot().State;
    switch (Action) {
    case ToolPlaybackAction::Play:
        if (State == PlayerState::Paused) {
            P.TogglePause();
        } else if (State != PlayerState::Playing && State != PlayerState::Loading && State != PlayerState::Buffering) {
            P.PlayCurrent();
        }
        return {};
    case ToolPlaybackAction::Pause:
        if (State == PlayerState::Playing) {
            P.TogglePause();
        }
        return {};
    case ToolPlaybackAction::Next: P.Next(); return {};
    case ToolPlaybackAction::Previous: P.Previous(); return {};
    }
    return {};
}

} // namespace unsignedhx
