#include "engine/Public/Migration/MigrationJob.h"

#include <algorithm>

#include <nlohmann/json.hpp>

namespace unsignedhx {

namespace {
    constexpr std::size_t MaxSongs = 100'000;

    const char* StateName(const JobItemState S) {
        switch (S) {
            case JobItemState::Pending: return "pending";
            case JobItemState::Done: return "done";
            case JobItemState::AlreadyThere: return "already";
            case JobItemState::NotFound: return "not_found";
            case JobItemState::Failed: return "failed";
        }
        return "pending";
    }

    JobItemState StateFromName(const std::string& N) {
        if (N == "done") {
            return JobItemState::Done;
        }
        if (N == "already") {
            return JobItemState::AlreadyThere;
        }
        if (N == "not_found") {
            return JobItemState::NotFound;
        }
        if (N == "failed") {
            return JobItemState::Failed;
        }
        return JobItemState::Pending;
    }

    MigrationPhase PhaseFromName(const std::string& N) {
        for (const MigrationPhase P : {MigrationPhase::Idle, MigrationPhase::Matching, MigrationPhase::Writing, MigrationPhase::Review, MigrationPhase::Done,
                                       MigrationPhase::Cancelled, MigrationPhase::Failed}) {
            if (N == MigrationPhaseName(P)) {
                return P;
            }
        }
        return MigrationPhase::Idle;
    }

    std::string Str(const nlohmann::json& J, const char* Name, const std::size_t Max = 300) {
        if (!J.is_object()) {
            return {};
        }
        const auto It = J.find(Name);
        return It != J.end() && It->is_string() ? CleanText(It->get<std::string>(), Max) : std::string();
    }

    std::vector<std::string> Strings(const nlohmann::json& J, const char* Name, const std::size_t MaxCount) {
        std::vector<std::string> Out;
        if (!J.is_object()) {
            return Out;
        }
        if (const auto It = J.find(Name); It != J.end() && It->is_array()) {
            for (const nlohmann::json& V : *It) {
                if (V.is_string() && Out.size() < MaxCount) {
                    Out.push_back(CleanText(V.get<std::string>(), 300));
                }
            }
        }
        return Out;
    }

    nlohmann::json EntityJson(const JobEntity& E) { return {{"name", E.Name}, {"artists", E.Artists}, {"state", StateName(E.State)}}; }

    JobEntity EntityFrom(const nlohmann::json& J) { return {Str(J, "name"), Strings(J, "artists", 16), StateFromName(Str(J, "state", 16))}; }

    bool IsTerminal(const MatchOutcome& M) {
        return M.bSkipped || M.bUserChosen || M.Confidence == MatchConfidence::Matched || M.Confidence == MatchConfidence::Uncertain ||
               M.Confidence == MatchConfidence::NotFound;
    }
} // namespace

const char* MigrationPhaseName(const MigrationPhase Phase) {
    switch (Phase) {
        case MigrationPhase::Idle: return "idle";
        case MigrationPhase::Matching: return "matching";
        case MigrationPhase::Writing: return "writing";
        case MigrationPhase::Review: return "review";
        case MigrationPhase::Done: return "done";
        case MigrationPhase::Cancelled: return "cancelled";
        case MigrationPhase::Failed: return "failed";
    }
    return "idle";
}

MigrationJob MigrationJob::Create(const SourceLibrary& Source, const MigrationSelection& Selection, const std::string& InAccountKey, const std::int64_t NowUnix) {
    MigrationJob Job;
    Job.Phase = MigrationPhase::Matching;
    Job.AccountKey = InAccountKey;
    Job.CreatedAtUnix = NowUnix;
    const auto Add = [&Job](const SourceTrack& T) -> std::string {
        std::string Key = T.Key();
        if (Job.Tracks.size() < MaxSongs || Job.Tracks.contains(Key)) {
            Job.Tracks.try_emplace(Key, T);
            return Key;
        }
        return {};
    };
    if (Selection.bLikedSongs) {
        std::set<std::string> Seen;
        for (const SourceTrack& T : Source.Liked) {
            if (std::string Key = Add(T); !Key.empty() && Seen.insert(Key).second) {
                Job.LikedKeys.push_back(std::move(Key));
            }
        }
    }
    if (Selection.bPlaylists) {
        for (std::size_t I = 0; I < Source.Playlists.size(); ++I) {
            const SourcePlaylist& P = Source.Playlists[I];
            const bool bChosen = Selection.PlaylistIndexes.empty() ||
                                 std::ranges::find(Selection.PlaylistIndexes, static_cast<int>(I)) != Selection.PlaylistIndexes.end();
            if (!bChosen || !P.bItemsReadable) {
                continue;
            }
            JobPlaylist Out;
            Out.Name = P.Name.empty() ? "Untitled playlist" : P.Name;
            Out.Description = P.Description;
            Out.SpotifyId = P.Id;
            for (const SourceTrack& T : P.Tracks) {
                if (std::string Key = Add(T); !Key.empty()) {
                    Out.TrackKeys.push_back(std::move(Key));
                }
            }
            Job.Playlists.push_back(std::move(Out));
        }
    }
    if (Selection.bAlbums) {
        for (const SourceAlbum& A : Source.Albums) {
            Job.Albums.push_back({A.Title, A.Artists, JobItemState::Pending});
        }
    }
    if (Selection.bArtists) {
        for (const SourceArtist& A : Source.Artists) {
            Job.Artists.push_back({A.Name, {}, JobItemState::Pending});
        }
    }
    return Job;
}

std::string MigrationJob::WritableVideoId(const MatchCache& Matches, const std::string& Key) {
    const MatchOutcome* M = Matches.Find(Key);
    if (!M || M->bSkipped || !IsValidVideoId(M->VideoId)) {
        return {};
    }
    return (M->Confidence == MatchConfidence::Matched || M->bUserChosen) ? M->VideoId : std::string();
}

MigrationStep MigrationJob::Next(const MatchCache& Matches) const {
    using K = MigrationStep::Kind;
    switch (Phase) {
        case MigrationPhase::Idle:
        case MigrationPhase::Done:
        case MigrationPhase::Cancelled:
        case MigrationPhase::Failed:
        case MigrationPhase::Review:
            return {};
        case MigrationPhase::Matching:
            for (const auto& [Key, Track] : Tracks) {
                const MatchOutcome* M = Matches.Find(Key);
                if (!M || !IsTerminal(*M)) {
                    return {K::MatchSong, Key, 0};
                }
            }
            return {K::None, {}, 0}; // the runner moves to Writing
        case MigrationPhase::Writing: {
            for (const std::string& Key : LikedKeys) {
                if (!LikedWritten.contains(Key) && !FailedKeys.contains(Key) && !WritableVideoId(Matches, Key).empty()) {
                    return {K::LikeSong, Key, 0};
                }
            }
            for (std::size_t I = 0; I < Playlists.size(); ++I) {
                const JobPlaylist& P = Playlists[I];
                const bool bPending = std::ranges::any_of(P.TrackKeys, [&](const std::string& Key) {
                    return !P.WrittenKeys.contains(Key) && !FailedKeys.contains(Key) && !WritableVideoId(Matches, Key).empty();
                });
                // A playlist with nothing matched is not created: no empty playlists appear on YouTube Music.
                if (bPending) {
                    return {K::FillPlaylist, {}, I};
                }
            }
            for (std::size_t I = 0; I < Albums.size(); ++I) {
                if (Albums[I].State == JobItemState::Pending) {
                    return {K::SaveAlbum, {}, I};
                }
            }
            for (std::size_t I = 0; I < Artists.size(); ++I) {
                if (Artists[I].State == JobItemState::Pending) {
                    return {K::FollowArtist, {}, I};
                }
            }
            const bool bNeedsReview = std::ranges::any_of(Tracks, [&](const auto& Entry) {
                const MatchOutcome* M = Matches.Find(Entry.first);
                return M && !M->bSkipped && !M->bUserChosen && (M->Confidence == MatchConfidence::Uncertain || M->Confidence == MatchConfidence::NotFound);
            });
            return bNeedsReview ? MigrationStep{K::EnterReview, {}, 0} : MigrationStep{K::Finish, {}, 0};
        }
    }
    return {};
}

MigrationCounts MigrationJob::Count(const MatchCache& Matches) const {
    MigrationCounts C;
    C.Songs = static_cast<int>(Tracks.size());
    for (const auto& [Key, Track] : Tracks) {
        const MatchOutcome* M = Matches.Find(Key);
        if (!M) {
            ++C.Pending;
        } else if (M->bSkipped) {
            ++C.Skipped;
        } else if (M->bUserChosen || M->Confidence == MatchConfidence::Matched) {
            ++C.Matched;
        } else if (M->Confidence == MatchConfidence::Uncertain) {
            ++C.Uncertain;
        } else if (M->Confidence == MatchConfidence::NotFound) {
            ++C.NotFound;
        } else {
            ++C.Pending;
        }
    }
    C.ToWrite = static_cast<int>(LikedKeys.size());
    C.Written = static_cast<int>(LikedWritten.size());
    for (const JobPlaylist& P : Playlists) {
        C.ToWrite += static_cast<int>(P.TrackKeys.size());
        C.Written += static_cast<int>(P.WrittenKeys.size());
        ++C.PlaylistsTotal;
        const bool bDone = std::ranges::all_of(P.TrackKeys, [&](const std::string& Key) { return P.WrittenKeys.contains(Key) || WritableVideoId(Matches, Key).empty(); });
        C.PlaylistsDone += bDone && (!P.YtmPlaylistId.empty() || P.TrackKeys.empty()) ? 1 : 0;
    }
    for (const JobEntity& A : Albums) {
        ++C.AlbumsTotal;
        C.AlbumsDone += A.State != JobItemState::Pending ? 1 : 0;
    }
    for (const JobEntity& A : Artists) {
        ++C.ArtistsTotal;
        C.ArtistsDone += A.State != JobItemState::Pending ? 1 : 0;
    }
    return C;
}

nlohmann::json MigrationJob::ToJson() const {
    nlohmann::json Songs = nlohmann::json::object();
    for (const auto& [Key, T] : Tracks) {
        Songs[Key] = unsignedhx::ToJson(T);
    }
    nlohmann::json Lists = nlohmann::json::array();
    for (const JobPlaylist& P : Playlists) {
        Lists.push_back({{"name", P.Name},
                         {"description", P.Description},
                         {"tracks", P.TrackKeys},
                         {"ytm_playlist_id", P.YtmPlaylistId},
                         {"written", std::vector<std::string>(P.WrittenKeys.begin(), P.WrittenKeys.end())},
                         {"spotify_id", P.SpotifyId}});
    }
    nlohmann::json AlbumsJson = nlohmann::json::array();
    for (const JobEntity& E : Albums) {
        AlbumsJson.push_back(EntityJson(E));
    }
    nlohmann::json ArtistsJson = nlohmann::json::array();
    for (const JobEntity& E : Artists) {
        ArtistsJson.push_back(EntityJson(E));
    }
    return {{"version", 1},
            {"phase", MigrationPhaseName(Phase)},
            {"paused", bPaused},
            {"account_key", AccountKey},
            {"created_at", CreatedAtUnix},
            {"last_error", LastError},
            {"songs", std::move(Songs)},
            {"liked", LikedKeys},
            {"liked_written", std::vector<std::string>(LikedWritten.begin(), LikedWritten.end())},
            {"failed", std::vector<std::string>(FailedKeys.begin(), FailedKeys.end())},
            {"playlists", std::move(Lists)},
            {"albums", std::move(AlbumsJson)},
            {"artists", std::move(ArtistsJson)}};
}

Result<MigrationJob> MigrationJob::FromJson(const nlohmann::json& Json) {
    if (!Json.is_object() || !Json.contains("version") || Json["version"] != 1) {
        return MakeError(ErrorCode::ParseError, "unknown migration job format");
    }
    MigrationJob Job;
    Job.Phase = PhaseFromName(Str(Json, "phase", 16));
    Job.bPaused = Json.contains("paused") && Json["paused"].is_boolean() && Json["paused"].get<bool>();
    Job.AccountKey = Str(Json, "account_key", 64);
    if (const auto It = Json.find("created_at"); It != Json.end() && It->is_number_integer()) {
        Job.CreatedAtUnix = It->get<std::int64_t>();
    }
    Job.LastError = Str(Json, "last_error");
    if (const auto It = Json.find("songs"); It != Json.end() && It->is_object()) {
        for (const auto& [Key, Value] : It->items()) {
            if (Job.Tracks.size() >= MaxSongs || Key.size() > 40 || !(Key.starts_with("sp:") || Key.starts_with("x:"))) {
                continue;
            }
            Job.Tracks[Key] = SourceTrackFromJson(Value);
        }
    }
    const auto Known = [&Job](const std::string& Key) { return Job.Tracks.contains(Key); };
    for (std::string& Key : Strings(Json, "liked", MaxSongs)) {
        if (Known(Key)) {
            Job.LikedKeys.push_back(std::move(Key));
        }
    }
    for (std::string& Key : Strings(Json, "liked_written", MaxSongs)) {
        if (Known(Key)) {
            Job.LikedWritten.insert(std::move(Key));
        }
    }
    for (std::string& Key : Strings(Json, "failed", MaxSongs)) {
        if (Known(Key)) {
            Job.FailedKeys.insert(std::move(Key));
        }
    }
    if (const auto It = Json.find("playlists"); It != Json.end() && It->is_array()) {
        for (const nlohmann::json& P : *It) {
            JobPlaylist Out;
            Out.Name = Str(P, "name", 200);
            Out.Description = Str(P, "description");
            Out.YtmPlaylistId = Str(P, "ytm_playlist_id", 64);
            Out.SpotifyId = Str(P, "spotify_id", 32);
            if (!Out.SpotifyId.empty() && !IsValidSpotifyId(Out.SpotifyId)) {
                Out.SpotifyId.clear();
            }
            if (!std::ranges::all_of(Out.YtmPlaylistId, [](const char C) { return std::isalnum(static_cast<unsigned char>(C)) || C == '_' || C == '-'; })) {
                Out.YtmPlaylistId.clear();
            }
            for (std::string& Key : Strings(P, "tracks", MaxSongs)) {
                if (Known(Key)) {
                    Out.TrackKeys.push_back(std::move(Key));
                }
            }
            for (std::string& Key : Strings(P, "written", MaxSongs)) {
                if (Known(Key)) {
                    Out.WrittenKeys.insert(std::move(Key));
                }
            }
            Job.Playlists.push_back(std::move(Out));
        }
    }
    if (const auto It = Json.find("albums"); It != Json.end() && It->is_array()) {
        for (const nlohmann::json& A : *It) {
            Job.Albums.push_back(EntityFrom(A));
        }
    }
    if (const auto It = Json.find("artists"); It != Json.end() && It->is_array()) {
        for (const nlohmann::json& A : *It) {
            Job.Artists.push_back(EntityFrom(A));
        }
    }
    return Job;
}

} // namespace unsignedhx
