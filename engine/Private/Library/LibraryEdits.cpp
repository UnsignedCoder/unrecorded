#include "engine/Public/Library/LibraryEdits.h"

#include <algorithm>

namespace unsignedhx {

namespace {
    std::string Bare(const std::string& Id) {
        return Id.starts_with("VL") ? Id.substr(2) : Id;
    }

    Playlist* Find(LibrarySnapshot& Library, const std::string& Id) {
        const std::string Want = Bare(Id);
        const auto It = std::ranges::find_if(Library.Playlists, [&Want](const Playlist& P) { return P.Id == Want; });
        return It == Library.Playlists.end() ? nullptr : &*It;
    }

    /** Index right after liked songs (where a new playlist goes, as YTM lists recent ones first). */
    std::size_t AfterLiked(const LibrarySnapshot& Library) {
        return !Library.Playlists.empty() && Library.Playlists.front().Id == "LM" ? 1 : 0;
    }
} // namespace

std::optional<Track> LibraryEdits::FindTrack(const LibrarySnapshot& Library, const std::string& VideoId) {
    for (const Playlist& P : Library.Playlists) {
        for (const Track& T : P.Tracks) {
            if (T.VideoId == VideoId) {
                return T;
            }
        }
    }
    return std::nullopt;
}

bool LibraryEdits::IsAlbumPlaylist(const std::string& PlaylistId) {
    return Bare(PlaylistId).starts_with("OLAK5uy_");
}

bool LibraryEdits::ApplyPlaylistEdits(LibrarySnapshot& Library, const std::string& PlaylistId, const std::vector<PlaylistEdit>& Edits, const TrackLookup& Lookup) {
    Playlist* P = Find(Library, PlaylistId);
    if (!P) {
        return false; // not synced yet: the refresh adds it
    }
    bool bChanged = false;
    for (const PlaylistEdit& E : Edits) {
        switch (E.Action) {
            case PlaylistEdit::Kind::AddVideo: {
                std::optional<Track> Known = Lookup ? Lookup(E.VideoId) : std::nullopt;
                if (!Known) {
                    break; // never invent a row: the refresh lists it with its real metadata
                }
                Known->SetVideoId.clear(); // the server assigns the entry id
                P->Tracks.push_back(std::move(*Known));
                ++P->TrackCount;
                bChanged = true;
                break;
            }
            case PlaylistEdit::Kind::RemoveVideo: {
                const auto It = std::ranges::find_if(P->Tracks, [&E](const Track& T) {
                    return E.SetVideoId.empty() ? T.VideoId == E.VideoId : T.SetVideoId == E.SetVideoId;
                });
                if (It == P->Tracks.end()) {
                    break;
                }
                P->Tracks.erase(It);
                P->TrackCount = std::max(0, P->TrackCount - 1);
                bChanged = true;
                break;
            }
            case PlaylistEdit::Kind::MoveBefore: {
                const auto It = std::ranges::find_if(P->Tracks, [&E](const Track& T) { return !E.SetVideoId.empty() && T.SetVideoId == E.SetVideoId; });
                if (It == P->Tracks.end()) {
                    break;
                }
                Track Moved = std::move(*It);
                P->Tracks.erase(It);
                const auto Before = E.BeforeSetVideoId.empty()
                                        ? P->Tracks.end()
                                        : std::ranges::find_if(P->Tracks, [&E](const Track& T) { return T.SetVideoId == E.BeforeSetVideoId; });
                P->Tracks.insert(Before, std::move(Moved)); // an unknown "before" moves it to the end, as YTM does
                bChanged = true;
                break;
            }
            case PlaylistEdit::Kind::Rename:
                if (!E.Value.empty() && P->Title != E.Value) {
                    P->Title = E.Value;
                    bChanged = true;
                }
                break;
            case PlaylistEdit::Kind::SetPrivacy:
                if (P->Privacy != E.Value) {
                    P->Privacy = E.Value;
                    bChanged = true;
                }
                break;
        }
    }
    return bChanged;
}

bool LibraryEdits::AddCreatedPlaylist(LibrarySnapshot& Library, const std::string& PlaylistId, const std::string& Title, const std::string& Description,
                                      const std::string& Privacy, const std::vector<std::string>& VideoIds, const TrackLookup& Lookup) {
    const std::string Id = Bare(PlaylistId);
    if (Id.empty() || Find(Library, Id)) {
        return false;
    }
    Playlist Created{.Id = Id, .Title = Title, .Description = Description, .Privacy = Privacy, .bOwned = true};
    for (const std::string& VideoId : VideoIds) {
        if (std::optional<Track> Known = Lookup ? Lookup(VideoId) : std::nullopt) {
            Known->SetVideoId.clear();
            Created.Tracks.push_back(std::move(*Known));
        }
    }
    Created.TrackCount = static_cast<int>(Created.Tracks.size()); // what we can show; the refresh brings the rest
    Library.Playlists.insert(Library.Playlists.begin() + static_cast<std::ptrdiff_t>(AfterLiked(Library)), std::move(Created));
    return true;
}

bool LibraryEdits::RemovePlaylist(LibrarySnapshot& Library, const std::string& PlaylistId) {
    const std::string Id = Bare(PlaylistId);
    return Id != "LM" && std::erase_if(Library.Playlists, [&Id](const Playlist& P) { return P.Id == Id; }) > 0;
}

bool LibraryEdits::ApplyTrackRating(LibrarySnapshot& Library, const std::string& VideoId, const LikeStatus Rating, const TrackLookup& Lookup) {
    bool bChanged = false;
    for (Playlist& P : Library.Playlists) {
        for (Track& T : P.Tracks) {
            if (T.VideoId == VideoId && T.Like != Rating) {
                T.Like = Rating;
                bChanged = true;
            }
        }
    }
    Playlist* Liked = Find(Library, "LM");
    if (!Liked) {
        return bChanged; // liked songs not synced yet
    }
    const bool bListed = std::ranges::any_of(Liked->Tracks, [&VideoId](const Track& T) { return T.VideoId == VideoId; });
    if (Rating == LikeStatus::Like) {
        if (bListed) {
            return bChanged;
        }
        std::optional<Track> Known = Lookup ? Lookup(VideoId) : std::nullopt;
        if (!Known) {
            return bChanged;
        }
        Known->Like = LikeStatus::Like;
        Known->SetVideoId.clear();
        Liked->Tracks.insert(Liked->Tracks.begin(), std::move(*Known)); // newest first
        ++Liked->TrackCount;
        return true;
    }
    if (!bListed) {
        return bChanged;
    }
    const auto Removed = std::erase_if(Liked->Tracks, [&VideoId](const Track& T) { return T.VideoId == VideoId; });
    Liked->TrackCount = std::max(0, Liked->TrackCount - static_cast<int>(Removed));
    return true;
}

bool LibraryEdits::ApplyPlaylistRating(LibrarySnapshot& Library, const std::string& PlaylistId, const LikeStatus Rating, const std::string& AlbumBrowseId) {
    if (Rating == LikeStatus::Like) {
        return false; // the card isn't known here: the refresh adds it
    }
    const std::string Id = Bare(PlaylistId);
    if (IsAlbumPlaylist(Id)) {
        return std::erase_if(Library.Albums, [&](const Card& C) { return (!Id.empty() && C.PlaylistId == Id) || (!AlbumBrowseId.empty() && C.BrowseId == AlbumBrowseId); }) > 0;
    }
    // Un-saving someone else's playlist takes it out of the library; an owned one stays (it is deleted, not un-liked).
    return std::erase_if(Library.Playlists, [&Id](const Playlist& P) { return P.Id == Id && !P.bOwned && P.Id != "LM"; }) > 0;
}

bool LibraryEdits::ApplySubscription(LibrarySnapshot& Library, const std::string& ChannelId, const bool bSubscribe) {
    if (bSubscribe || ChannelId.empty()) {
        return false; // the artist card isn't known here: the refresh adds it
    }
    return std::erase_if(Library.Subscriptions, [&ChannelId](const Card& C) { return C.BrowseId == ChannelId; }) > 0;
}

bool LibraryEdits::Restore(LibrarySnapshot& Now, const LibrarySnapshot& Before, const LibraryTarget& Target) {
    const auto RestorePlaylist = [&Now, &Before](const std::string& Id) {
        const auto Old = std::ranges::find_if(Before.Playlists, [&Id](const Playlist& P) { return P.Id == Id; });
        Playlist* Current = Find(Now, Id);
        if (Old == Before.Playlists.end()) {
            return Current && RemovePlaylist(Now, Id);
        }
        if (Current) {
            *Current = *Old;
            return true;
        }
        const auto At = std::min(static_cast<std::size_t>(Old - Before.Playlists.begin()), Now.Playlists.size());
        Now.Playlists.insert(Now.Playlists.begin() + static_cast<std::ptrdiff_t>(At), *Old);
        return true;
    };
    switch (Target.Section) {
        case LibrarySection::Playlist:
            return RestorePlaylist(Bare(Target.PlaylistId));
        case LibrarySection::Liked:
            return RestorePlaylist("LM");
        case LibrarySection::PlaylistList: {
            // Put back what a refused delete or un-save took out, where it was.
            bool bChanged = false;
            for (std::size_t I = 0; I < Before.Playlists.size(); ++I) {
                if (!Find(Now, Before.Playlists[I].Id)) {
                    Now.Playlists.insert(Now.Playlists.begin() + static_cast<std::ptrdiff_t>(std::min(I, Now.Playlists.size())), Before.Playlists[I]);
                    bChanged = true;
                }
            }
            return bChanged;
        }
        case LibrarySection::Albums:
            Now.Albums = Before.Albums;
            return true;
        case LibrarySection::Subscriptions:
            Now.Subscriptions = Before.Subscriptions;
            return true;
    }
    return false;
}

} // namespace unsignedhx
