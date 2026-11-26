#include "engine/Public/InnerTube/MusicApi.h"

#include <nlohmann/json.hpp>

#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/InnerTube/InnerTubeClient.h"
#include "engine/Public/InnerTube/Parsers/Nav.h"
#include "engine/Public/Lyrics/YtmTimedProvider.h"

namespace unsignedhx {

using nlohmann::json;

namespace {
    /** InnerTube mutations answer {"status":"STATUS_SUCCEEDED"} or with actions; treat explicit failure as an error. */
    Result<void> CheckMutation(const Result<json>& Response, const char* What) {
        if (!Response) {
            return std::unexpected(Response.error());
        }
        const std::string Status = Response->value("status", "");
        if (Status == "STATUS_FAILED") {
            YTM_LOG(LogInnerTube, Warning, "{} reported STATUS_FAILED", What);
            return MakeError(ErrorCode::HttpError, std::string(What) + " failed");
        }
        return {};
    }

    bool IsValidVideoId(const std::string& Id) {
        return Id.size() == 11 && Id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == std::string::npos;
    }
} // namespace

MusicApi::MusicApi(InnerTubeClient& InClient) : Client(InClient) {}

Result<ShelfPage> MusicApi::GetShelfPage(const std::string& BrowseId, const std::string& Params, const std::stop_token& Token) {
    json Body = {{"browseId", BrowseId}};
    if (!Params.empty()) {
        Body["params"] = Params;
    }
    Result<json> Response = Client.Post("browse", std::move(Body), Token);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    return Pages::ParseShelfPage(*Response);
}

Result<ShelfPage> MusicApi::GetCharts(const std::string& CountryCode, const std::stop_token& Token) {
    if (CountryCode.size() != 2 || CountryCode.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ") != std::string::npos) {
        return MakeError(ErrorCode::InvalidArgument, "country code must be two upper-case letters");
    }
    Result<json> Response = Client.Post("browse", {{"browseId", "FEmusic_charts"}, {"formData", {{"selectedValues", json::array({CountryCode})}}}}, Token);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    return Pages::ParseShelfPage(*Response);
}

Result<ShelfPage> MusicApi::GetContinuation(const std::string& ContinuationToken, const std::stop_token& Token) {
    Result<json> Response = Client.Post("browse", {{"continuation", ContinuationToken}}, Token);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    return Pages::ParseContinuation(*Response);
}

Result<Playlist> MusicApi::GetPlaylistFirstPage(const std::string& PlaylistId, const std::stop_token& Token) {
    const std::string BrowseId = PlaylistId.starts_with("VL") ? PlaylistId : "VL" + PlaylistId;
    Result<json> Response = Client.Post("browse", {{"browseId", BrowseId}}, Token);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    return Pages::ParsePlaylist(*Response, BrowseId);
}

Result<Playlist> MusicApi::GetPlaylistContinuation(const std::string& ContinuationToken, const std::stop_token& Token) {
    Result<ShelfPage> More = GetContinuation(ContinuationToken, Token);
    if (!More) {
        return std::unexpected(More.error());
    }
    Playlist Out;
    if (More->Shelves.empty()) {
        return Out; // nothing more: an empty batch with no token ends the list
    }
    Out.Tracks = std::move(More->Shelves.front().Tracks);
    Out.ContinuationToken = More->ContinuationToken.empty() ? More->Shelves.front().ContinuationToken : More->ContinuationToken;
    if (Out.ContinuationToken == ContinuationToken) {
        Out.ContinuationToken.clear(); // a token that points at itself would loop forever
    }
    return Out;
}

Result<Playlist> MusicApi::GetPlaylist(const std::string& PlaylistId, const int MaxTracks, const std::stop_token& Token) {
    Result<Playlist> Out = GetPlaylistFirstPage(PlaylistId, Token);
    if (!Out) {
        return Out;
    }
    // Follow continuations one after another (each one is rate-limited by the client).
    while (!Out->ContinuationToken.empty() && static_cast<int>(Out->Tracks.size()) < MaxTracks && !Token.stop_requested()) {
        Result<Playlist> More = GetPlaylistContinuation(Out->ContinuationToken, Token);
        if (!More || More->Tracks.empty()) {
            break;
        }
        for (Track& T : More->Tracks) {
            Out->Tracks.push_back(std::move(T));
        }
        Out->ContinuationToken = std::move(More->ContinuationToken);
    }
    if (static_cast<int>(Out->Tracks.size()) > MaxTracks) {
        Out->Tracks.resize(static_cast<std::size_t>(MaxTracks));
    }
    return Out;
}

Result<Album> MusicApi::GetAlbum(const std::string& BrowseId, const std::stop_token& Token) {
    Result<json> Response = Client.Post("browse", {{"browseId", BrowseId}}, Token);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    return Pages::ParseAlbum(*Response, BrowseId);
}

Result<Artist> MusicApi::GetArtist(const std::string& ChannelId, const std::stop_token& Token) {
    Result<json> Response = Client.Post("browse", {{"browseId", ChannelId}}, Token);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    return Pages::ParseArtist(*Response, ChannelId);
}

Result<Pages::SearchResults> MusicApi::Search(const std::string& Query, const std::string& ChipParams, const std::stop_token& Token) {
    json Body = {{"query", Query}};
    if (!ChipParams.empty()) {
        Body["params"] = ChipParams;
    }
    Result<json> Response = Client.Post("search", std::move(Body), Token);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    return Pages::ParseSearch(*Response);
}

Result<std::vector<std::string>> MusicApi::GetSearchSuggestions(const std::string& Partial, const std::stop_token& Token) {
    Result<json> Response = Client.Post("music/get_search_suggestions", {{"input", Partial}}, Token);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    return Pages::ParseSearchSuggestions(*Response);
}

Result<Pages::WatchNext> MusicApi::GetWatchNext(const std::string& VideoId, const std::string& PlaylistId, const std::stop_token& Token) {
    json Body = {{"isAudioOnly", true}, {"enablePersistentPlaylistPanel", true}, {"tunerSettingValue", "AUTOMIX_SETTING_NORMAL"}};
    if (!VideoId.empty()) {
        Body["videoId"] = VideoId; // a playlist radio ("RDAMPL...") starts without one
    }
    if (!PlaylistId.empty()) {
        Body["playlistId"] = PlaylistId;
    }
    Result<json> Response = Client.Post("next", std::move(Body), Token);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    return Pages::ParseWatchNext(*Response);
}

Result<std::optional<Pages::PlainLyrics>> MusicApi::GetLyrics(const std::string& LyricsBrowseId, const std::stop_token& Token) {
    Result<json> Response = Client.Post("browse", {{"browseId", LyricsBrowseId}}, Token);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    return Pages::ParseLyrics(*Response);
}

Result<std::optional<Lyrics::Document>> MusicApi::GetTimedLyrics(const std::string& LyricsBrowseId, const std::int64_t TrackDurationMs,
                                                              const std::stop_token& Token) {
    Result<json> Response = Client.PostAs(ClientProfiles::AndroidMusic(), "browse", {{"browseId", LyricsBrowseId}}, Token);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    return Lyrics::ParseYtmTimedLyrics(*Response, TrackDurationMs);
}

Result<std::vector<Track>> MusicApi::GetQueueTracks(const std::vector<std::string>& VideoIds, const std::stop_token& Token) {
    json Ids = json::array();
    for (const std::string& Id : VideoIds) {
        if (IsValidVideoId(Id)) {
            Ids.push_back(Id);
        }
    }
    Result<json> Response = Client.Post("music/get_queue", {{"videoIds", Ids}}, Token);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    return Pages::ParseQueue(*Response);
}

Result<void> MusicApi::RateTrack(const std::string& VideoId, const LikeStatus Rating, const std::stop_token& Token) {
    if (!IsValidVideoId(VideoId)) {
        return MakeError(ErrorCode::InvalidArgument, "invalid video id");
    }
    const char* Endpoint = Rating == LikeStatus::Like ? "like/like" : Rating == LikeStatus::Dislike ? "like/dislike" : "like/removelike";
    return CheckMutation(Client.Post(Endpoint, {{"target", {{"videoId", VideoId}}}}, Token), Endpoint);
}

Result<void> MusicApi::RatePlaylist(const std::string& PlaylistId, const LikeStatus Rating, const std::stop_token& Token) {
    const std::string Id = PlaylistId.starts_with("VL") ? PlaylistId.substr(2) : PlaylistId;
    if (Id.empty() || Id.size() > 128 || Id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != std::string::npos) {
        return MakeError(ErrorCode::InvalidArgument, "invalid playlist id");
    }
    const char* Endpoint = Rating == LikeStatus::Like ? "like/like" : Rating == LikeStatus::Dislike ? "like/dislike" : "like/removelike";
    return CheckMutation(Client.Post(Endpoint, {{"target", {{"playlistId", Id}}}}, Token), Endpoint);
}

Result<std::string> MusicApi::CreatePlaylist(const std::string& Title, const std::string& Description, const std::string& Privacy,
                                             const std::vector<std::string>& VideoIds, const std::stop_token& Token) {
    if (Privacy != "PUBLIC" && Privacy != "UNLISTED" && Privacy != "PRIVATE") {
        return MakeError(ErrorCode::InvalidArgument, "privacy must be PUBLIC, UNLISTED or PRIVATE");
    }
    json Body = {{"title", Title}, {"description", Description}, {"privacyStatus", Privacy}};
    if (!VideoIds.empty()) {
        Body["videoIds"] = VideoIds;
    }
    Result<json> Response = Client.Post("playlist/create", std::move(Body), Token);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    std::string Id = Response->value("playlistId", "");
    if (Id.empty()) {
        Nav::ReportDrift("CreatePlaylist.playlistId");
        return MakeError(ErrorCode::ParseError, "playlist/create returned no id");
    }
    return Id;
}

Result<void> MusicApi::DeletePlaylist(const std::string& PlaylistId, const std::stop_token& Token) {
    const std::string Id = PlaylistId.starts_with("VL") ? PlaylistId.substr(2) : PlaylistId;
    return CheckMutation(Client.Post("playlist/delete", {{"playlistId", Id}}, Token), "playlist/delete");
}

Result<void> MusicApi::EditPlaylist(const std::string& PlaylistId, const std::vector<PlaylistEdit>& Edits, const std::stop_token& Token) {
    json Actions = json::array();
    for (const PlaylistEdit& Edit : Edits) {
        switch (Edit.Action) {
            case PlaylistEdit::Kind::AddVideo:
                Actions.push_back({{"action", "ACTION_ADD_VIDEO"}, {"addedVideoId", Edit.VideoId}, {"dedupeOption", "DEDUPE_OPTION_SKIP"}});
                break;
            case PlaylistEdit::Kind::RemoveVideo:
                Actions.push_back({{"action", "ACTION_REMOVE_VIDEO"}, {"setVideoId", Edit.SetVideoId}, {"removedVideoId", Edit.VideoId}});
                break;
            case PlaylistEdit::Kind::MoveBefore: {
                json Move = {{"action", "ACTION_MOVE_VIDEO_BEFORE"}, {"setVideoId", Edit.SetVideoId}};
                if (!Edit.BeforeSetVideoId.empty()) {
                    Move["movedSetVideoIdSuccessor"] = Edit.BeforeSetVideoId;
                }
                Actions.push_back(std::move(Move));
                break;
            }
            case PlaylistEdit::Kind::Rename:
                Actions.push_back({{"action", "ACTION_SET_PLAYLIST_NAME"}, {"playlistName", Edit.Value}});
                break;
            case PlaylistEdit::Kind::SetPrivacy:
                Actions.push_back({{"action", "ACTION_SET_PLAYLIST_PRIVACY"}, {"playlistPrivacy", Edit.Value}});
                break;
        }
    }
    const std::string Id = PlaylistId.starts_with("VL") ? PlaylistId.substr(2) : PlaylistId;
    return CheckMutation(Client.Post("browse/edit_playlist", {{"playlistId", Id}, {"actions", Actions}}, Token), "browse/edit_playlist");
}

Result<void> MusicApi::SendFeedback(const std::vector<std::string>& FeedbackTokens, const std::stop_token& Token) {
    if (FeedbackTokens.empty()) {
        return MakeError(ErrorCode::InvalidArgument, "no feedback tokens");
    }
    return CheckMutation(Client.Post("feedback", {{"feedbackTokens", FeedbackTokens}}, Token), "feedback");
}

Result<void> MusicApi::SetSubscribed(const std::string& ChannelId, const bool bSubscribe, const std::stop_token& Token, const std::string& Params) {
    if (!ChannelId.starts_with("UC") || ChannelId.size() > 64) {
        return MakeError(ErrorCode::InvalidArgument, "invalid channel id");
    }
    const char* Endpoint = bSubscribe ? "subscription/subscribe" : "subscription/unsubscribe";
    json Body = {{"channelIds", json::array({ChannelId})}};
    if (bSubscribe && !Params.empty()) {
        Body["params"] = Params;
    }
    return CheckMutation(Client.Post(Endpoint, std::move(Body), Token), Endpoint);
}

} // namespace unsignedhx
