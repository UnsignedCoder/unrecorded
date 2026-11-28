#include "engine/Public/Model/Models.h"

#include <algorithm>
#include <cstdint>

#include <nlohmann/json.hpp>

namespace unsignedhx {

namespace {
    const char* LikeName(const LikeStatus Like) {
        switch (Like) {
            case LikeStatus::Indifferent: return "INDIFFERENT";
            case LikeStatus::Like:        return "LIKE";
            case LikeStatus::Dislike:     return "DISLIKE";
        }
        return "INDIFFERENT";
    }

    template <typename T>
    nlohmann::json ArrayOf(const std::vector<T>& Items) {
        nlohmann::json Array = nlohmann::json::array();
        for (const T& Item : Items) {
            Array.push_back(ToJson(Item));
        }
        return Array;
    }
} // namespace

const char* ItemKindName(const ItemKind Kind) {
    switch (Kind) {
        case ItemKind::Unknown:  return "unknown";
        case ItemKind::Song:     return "song";
        case ItemKind::Video:    return "video";
        case ItemKind::Album:    return "album";
        case ItemKind::Single:   return "single";
        case ItemKind::Playlist: return "playlist";
        case ItemKind::Artist:   return "artist";
        case ItemKind::Podcast:  return "podcast";
        case ItemKind::Episode:  return "episode";
        case ItemKind::Mood:     return "mood";
    }
    return "unknown";
}

nlohmann::json ToJson(const ArtistRef& Value) { return {{"id", Value.Id}, {"name", Value.Name}}; }
nlohmann::json ToJson(const AlbumRef& Value) { return {{"id", Value.Id}, {"name", Value.Name}}; }

nlohmann::json ToJson(const Track& Value) {
    return {
        {"video_id", Value.VideoId},
        {"title", Value.Title},
        {"artists", ArrayOf(Value.Artists)},
        {"album", ToJson(Value.Album)},
        {"duration_seconds", Value.DurationSeconds},
        {"duration_label", Value.DurationLabel},
        {"explicit", Value.bExplicit},
        {"thumbnail_url", Value.ThumbnailUrl},
        {"set_video_id", Value.SetVideoId},
        {"like_status", LikeName(Value.Like)},
        {"is_available", Value.bIsAvailable},
        {"feedback_tokens", {{"add", Value.FeedbackAddToken}, {"remove", Value.FeedbackRemoveToken}, {"history_remove", Value.FeedbackHistoryRemoveToken}}},
    };
}

Track TrackFromJson(const nlohmann::json& Json) {
    Track Value;
    if (!Json.is_object()) {
        return Value;
    }
    // nlohmann's value() throws on a type mismatch; read each field only if it has the right type.
    const auto Text = [](const nlohmann::json& Object, const char* Key) -> std::string {
        const auto It = Object.find(Key);
        return It != Object.end() && It->is_string() ? It->get<std::string>() : std::string();
    };
    const auto Flag = [&Json](const char* Key, const bool bDefault) {
        const auto It = Json.find(Key);
        return It != Json.end() && It->is_boolean() ? It->get<bool>() : bDefault;
    };
    Value.VideoId = Text(Json, "video_id");
    Value.Title = Text(Json, "title");
    if (const auto It = Json.find("artists"); It != Json.end() && It->is_array()) {
        for (const auto& A : *It) {
            if (A.is_object()) {
                Value.Artists.push_back({Text(A, "id"), Text(A, "name")});
            }
        }
    }
    if (const auto It = Json.find("album"); It != Json.end() && It->is_object()) {
        Value.Album = {Text(*It, "id"), Text(*It, "name")};
    }
    if (const auto It = Json.find("duration_seconds"); It != Json.end() && It->is_number_integer()) {
        Value.DurationSeconds = static_cast<int>(std::clamp<std::int64_t>(It->get<std::int64_t>(), 0, 1'000'000'000));
    }
    Value.DurationLabel = Text(Json, "duration_label");
    Value.bExplicit = Flag("explicit", false);
    Value.ThumbnailUrl = Text(Json, "thumbnail_url");
    Value.SetVideoId = Text(Json, "set_video_id");
    const std::string Like = Text(Json, "like_status");
    Value.Like = Like == "LIKE" ? LikeStatus::Like : Like == "DISLIKE" ? LikeStatus::Dislike : LikeStatus::Indifferent;
    Value.bIsAvailable = Flag("is_available", true);
    if (const auto It = Json.find("feedback_tokens"); It != Json.end() && It->is_object()) {
        Value.FeedbackAddToken = Text(*It, "add");
        Value.FeedbackRemoveToken = Text(*It, "remove");
        Value.FeedbackHistoryRemoveToken = Text(*It, "history_remove");
    }
    return Value;
}

namespace {
    std::string TextOf(const nlohmann::json& Object, const char* Key) {
        const auto It = Object.find(Key);
        return It != Object.end() && It->is_string() ? It->get<std::string>() : std::string();
    }

    bool FlagOf(const nlohmann::json& Object, const char* Key, const bool bDefault) {
        const auto It = Object.find(Key);
        return It != Object.end() && It->is_boolean() ? It->get<bool>() : bDefault;
    }

    std::vector<std::pair<std::string, std::string>> PairsOf(const nlohmann::json& Object, const char* Key, const char* First, const char* Second) {
        std::vector<std::pair<std::string, std::string>> Out;
        if (const auto It = Object.find(Key); It != Object.end() && It->is_array()) {
            for (const auto& Entry : *It) {
                if (Entry.is_object()) {
                    Out.emplace_back(TextOf(Entry, First), TextOf(Entry, Second));
                }
            }
        }
        return Out;
    }
} // namespace

Card CardFromJson(const nlohmann::json& Json) {
    Card Value;
    if (!Json.is_object()) {
        return Value;
    }
    const std::string Kind = TextOf(Json, "kind");
    for (const ItemKind K : {ItemKind::Song, ItemKind::Video, ItemKind::Album, ItemKind::Single, ItemKind::Playlist, ItemKind::Artist, ItemKind::Podcast,
                             ItemKind::Episode, ItemKind::Mood}) {
        if (Kind == ItemKindName(K)) {
            Value.Kind = K;
        }
    }
    Value.Title = TextOf(Json, "title");
    Value.Subtitle = TextOf(Json, "subtitle");
    Value.BrowseId = TextOf(Json, "browse_id");
    Value.BrowseParams = TextOf(Json, "browse_params");
    Value.VideoId = TextOf(Json, "video_id");
    Value.PlaylistId = TextOf(Json, "playlist_id");
    Value.ThumbnailUrl = TextOf(Json, "thumbnail_url");
    Value.Year = TextOf(Json, "year");
    Value.bExplicit = FlagOf(Json, "explicit", false);
    if (const auto It = Json.find("artists"); It != Json.end() && It->is_array()) {
        for (const auto& A : *It) {
            if (A.is_object()) {
                Value.Artists.push_back({TextOf(A, "id"), TextOf(A, "name")});
            }
        }
    }
    return Value;
}

Shelf ShelfFromJson(const nlohmann::json& Json) {
    Shelf Value;
    if (!Json.is_object()) {
        return Value;
    }
    Value.Title = TextOf(Json, "title");
    Value.Strapline = TextOf(Json, "strapline");
    Value.MoreBrowseId = TextOf(Json, "more_browse_id");
    Value.MoreBrowseParams = TextOf(Json, "more_browse_params");
    Value.ContinuationToken = TextOf(Json, "continuation");
    if (const auto It = Json.find("cards"); It != Json.end() && It->is_array()) {
        for (const auto& C : *It) {
            Value.Cards.push_back(CardFromJson(C));
        }
    }
    if (const auto It = Json.find("tracks"); It != Json.end() && It->is_array()) {
        for (const auto& T : *It) {
            Value.Tracks.push_back(TrackFromJson(T));
        }
    }
    return Value;
}

ShelfPage ShelfPageFromJson(const nlohmann::json& Json) {
    ShelfPage Value;
    if (!Json.is_object()) {
        return Value;
    }
    Value.Title = TextOf(Json, "title");
    Value.ContinuationToken = TextOf(Json, "continuation");
    Value.Country = TextOf(Json, "country");
    Value.Chips = PairsOf(Json, "chips", "label", "params");
    Value.Countries = PairsOf(Json, "countries", "name", "code");
    if (const auto It = Json.find("shelves"); It != Json.end() && It->is_array()) {
        for (const auto& S : *It) {
            Value.Shelves.push_back(ShelfFromJson(S));
        }
    }
    return Value;
}

Album AlbumFromJson(const nlohmann::json& Json) {
    Album Value;
    if (!Json.is_object()) {
        return Value;
    }
    Value.BrowseId = TextOf(Json, "browse_id");
    Value.AudioPlaylistId = TextOf(Json, "audio_playlist_id");
    Value.Title = TextOf(Json, "title");
    Value.Type = TextOf(Json, "type");
    Value.Year = TextOf(Json, "year");
    Value.ThumbnailUrl = TextOf(Json, "thumbnail_url");
    Value.Description = TextOf(Json, "description");
    Value.DurationLabel = TextOf(Json, "duration_label");
    Value.bExplicit = FlagOf(Json, "explicit", false);
    Value.bInLibrary = FlagOf(Json, "in_library", false);
    if (const auto It = Json.find("track_count"); It != Json.end() && It->is_number_integer()) {
        Value.TrackCount = static_cast<int>(std::clamp<std::int64_t>(It->get<std::int64_t>(), 0, 1'000'000));
    }
    if (const auto It = Json.find("artists"); It != Json.end() && It->is_array()) {
        for (const auto& A : *It) {
            if (A.is_object()) {
                Value.Artists.push_back({TextOf(A, "id"), TextOf(A, "name")});
            }
        }
    }
    if (const auto It = Json.find("tracks"); It != Json.end() && It->is_array()) {
        for (const auto& T : *It) {
            Value.Tracks.push_back(TrackFromJson(T));
        }
    }
    if (const auto It = Json.find("more_shelves"); It != Json.end() && It->is_array()) {
        for (const auto& S : *It) {
            Value.MoreShelves.push_back(ShelfFromJson(S));
        }
    }
    return Value;
}

Artist ArtistFromJson(const nlohmann::json& Json) {
    Artist Value;
    if (!Json.is_object()) {
        return Value;
    }
    Value.ChannelId = TextOf(Json, "channel_id");
    Value.Name = TextOf(Json, "name");
    Value.Description = TextOf(Json, "description");
    Value.ThumbnailUrl = TextOf(Json, "thumbnail_url");
    Value.SubscriberCountText = TextOf(Json, "subscribers");
    Value.MonthlyListenersText = TextOf(Json, "monthly_listeners");
    Value.bSubscribed = FlagOf(Json, "subscribed", false);
    Value.ShuffleId = TextOf(Json, "shuffle_id");
    Value.RadioId = TextOf(Json, "radio_id");
    Value.SubscribeParams = TextOf(Json, "subscribe_params");
    if (const auto It = Json.find("shelves"); It != Json.end() && It->is_array()) {
        for (const auto& S : *It) {
            Value.Shelves.push_back(ShelfFromJson(S));
        }
    }
    return Value;
}

nlohmann::json ToJson(const Card& Value) {
    return {{"kind", ItemKindName(Value.Kind)}, {"title", Value.Title},       {"subtitle", Value.Subtitle},
            {"browse_id", Value.BrowseId},      {"browse_params", Value.BrowseParams}, {"video_id", Value.VideoId},   {"playlist_id", Value.PlaylistId},
            {"thumbnail_url", Value.ThumbnailUrl}, {"artists", ArrayOf(Value.Artists)}, {"year", Value.Year},
            {"explicit", Value.bExplicit}};
}

nlohmann::json ToJson(const Shelf& Value) {
    return {{"title", Value.Title},          {"strapline", Value.Strapline}, {"more_browse_id", Value.MoreBrowseId}, {"more_browse_params", Value.MoreBrowseParams},
            {"cards", ArrayOf(Value.Cards)}, {"tracks", ArrayOf(Value.Tracks)}, {"continuation", Value.ContinuationToken}};
}

nlohmann::json ToJson(const Playlist& Value) {
    return {{"playlist_id", Value.Id},   {"title", Value.Title},          {"description", Value.Description},
            {"author", Value.Author},    {"privacy", Value.Privacy},      {"track_count", Value.TrackCount},
            {"thumbnail_url", Value.ThumbnailUrl}, {"owned", Value.bOwned}, {"author_id", Value.AuthorId},
            {"year", Value.Year},        {"duration_label", Value.DurationLabel}, {"tracks", ArrayOf(Value.Tracks)},
            {"continuation", Value.ContinuationToken}};
}

nlohmann::json ToJson(const Album& Value) {
    return {{"browse_id", Value.BrowseId}, {"audio_playlist_id", Value.AudioPlaylistId}, {"title", Value.Title},
            {"type", Value.Type},          {"year", Value.Year},                          {"artists", ArrayOf(Value.Artists)},
            {"thumbnail_url", Value.ThumbnailUrl}, {"description", Value.Description},   {"track_count", Value.TrackCount},
            {"duration_label", Value.DurationLabel}, {"explicit", Value.bExplicit},       {"tracks", ArrayOf(Value.Tracks)},
            {"more_shelves", ArrayOf(Value.MoreShelves)}, {"in_library", Value.bInLibrary}};
}

nlohmann::json ToJson(const Artist& Value) {
    return {{"channel_id", Value.ChannelId}, {"name", Value.Name},           {"description", Value.Description},
            {"thumbnail_url", Value.ThumbnailUrl}, {"subscribers", Value.SubscriberCountText}, {"monthly_listeners", Value.MonthlyListenersText},
            {"subscribed", Value.bSubscribed},     {"shuffle_id", Value.ShuffleId}, {"radio_id", Value.RadioId},
            {"shelves", ArrayOf(Value.Shelves)}, {"subscribe_params", Value.SubscribeParams}};
}

nlohmann::json ToJson(const ShelfPage& Value) {
    nlohmann::json Chips = nlohmann::json::array();
    for (const auto& [Label, Params] : Value.Chips) {
        Chips.push_back({{"label", Label}, {"params", Params}});
    }
    nlohmann::json Countries = nlohmann::json::array();
    for (const auto& [Name, Code] : Value.Countries) {
        Countries.push_back({{"name", Name}, {"code", Code}});
    }
    return {{"title", Value.Title},       {"shelves", ArrayOf(Value.Shelves)}, {"chips", Chips}, {"continuation", Value.ContinuationToken},
            {"countries", Countries}, {"country", Value.Country}};
}

} // namespace unsignedhx
