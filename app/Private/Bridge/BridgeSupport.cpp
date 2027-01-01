#include "app/Public/Bridge/BridgeSupport.h"

namespace unsignedhx::Convert {

QVariantMap ToVariant(const ArtistRef& Value) {
    return {{"id", Q(Value.Id)}, {"name", Q(Value.Name)}};
}

QVariantList ToVariant(const std::vector<ArtistRef>& Values) {
    QVariantList Out;
    for (const ArtistRef& A : Values) {
        Out.push_back(ToVariant(A));
    }
    return Out;
}

QString ArtistsText(const std::vector<ArtistRef>& Artists) {
    QStringList Names;
    for (const ArtistRef& A : Artists) {
        Names.push_back(Q(A.Name));
    }
    return Names.join(QStringLiteral(", "));
}

QVariantMap ToVariant(const Track& Value) {
    const char* Like = Value.Like == LikeStatus::Like ? "like" : Value.Like == LikeStatus::Dislike ? "dislike" : "none";
    return {
        {"videoId", Q(Value.VideoId)},
        {"title", Q(Value.Title)},
        {"artists", ToVariant(Value.Artists)},
        {"artistsText", ArtistsText(Value.Artists)},
        {"albumId", Q(Value.Album.Id)},
        {"albumName", Q(Value.Album.Name)},
        {"duration", Value.DurationSeconds},
        {"durationLabel", Q(Value.DurationLabel)},
        {"explicit", Value.bExplicit},
        {"thumbnail", Q(Value.ThumbnailUrl)},
        {"setVideoId", Q(Value.SetVideoId)},
        {"like", QString::fromLatin1(Like)},
        {"available", Value.bIsAvailable},
    };
}

QVariantList ToVariant(const std::vector<Track>& Values) {
    QVariantList Out;
    Out.reserve(static_cast<qsizetype>(Values.size()));
    for (const Track& T : Values) {
        Out.push_back(ToVariant(T));
    }
    return Out;
}

QVariantMap ToVariant(const Card& Value) {
    return {
        {"kind", QString::fromLatin1(ItemKindName(Value.Kind))},
        {"title", Q(Value.Title)},
        {"subtitle", Q(Value.Subtitle)},
        {"browseId", Q(Value.BrowseId)},
        {"browseParams", Q(Value.BrowseParams)},
        {"videoId", Q(Value.VideoId)},
        {"playlistId", Q(Value.PlaylistId)},
        {"thumbnail", Q(Value.ThumbnailUrl)},
        {"artists", ToVariant(Value.Artists)},
        {"year", Q(Value.Year)},
        {"explicit", Value.bExplicit},
    };
}

QVariantMap ToVariant(const Shelf& Value) {
    QVariantList Cards;
    for (const Card& C : Value.Cards) {
        Cards.push_back(ToVariant(C));
    }
    return {
        {"title", Q(Value.Title)},
        {"strapline", Q(Value.Strapline)},
        {"moreBrowseId", Q(Value.MoreBrowseId)},
        {"moreBrowseParams", Q(Value.MoreBrowseParams)},
        {"cards", Cards},
        {"tracks", ToVariant(Value.Tracks)},
    };
}

Track TrackFromVariant(const QVariantMap& Value) {
    Track T;
    T.VideoId = S(Value.value("videoId").toString());
    T.Title = S(Value.value("title").toString());
    for (const QVariant& A : Value.value("artists").toList()) {
        const QVariantMap M = A.toMap();
        T.Artists.push_back(ArtistRef{S(M.value("id").toString()), S(M.value("name").toString())});
    }
    // Downloads keep only the joined names: one artist without a link, rather than none.
    if (const QString Joined = Value.value("artistsText").toString(); T.Artists.empty() && !Joined.isEmpty()) {
        T.Artists.push_back(ArtistRef{{}, S(Joined)});
    }
    T.Album = AlbumRef{S(Value.value("albumId").toString()), S(Value.value("albumName").toString())};
    T.DurationSeconds = Value.value("duration").toInt();
    T.DurationLabel = S(Value.value("durationLabel").toString());
    T.bExplicit = Value.value("explicit").toBool();
    T.ThumbnailUrl = S(Value.value("thumbnail").toString());
    T.SetVideoId = S(Value.value("setVideoId").toString());
    T.bIsAvailable = Value.value("available", true).toBool();
    return T;
}

QString StateName(const PlayerState State) {
    switch (State) {
        case PlayerState::Idle: return QStringLiteral("idle");
        case PlayerState::Loading: return QStringLiteral("loading");
        case PlayerState::Buffering: return QStringLiteral("buffering");
        case PlayerState::Playing: return QStringLiteral("playing");
        case PlayerState::Paused: return QStringLiteral("paused");
        case PlayerState::Ended: return QStringLiteral("ended");
        case PlayerState::Error: return QStringLiteral("error");
    }
    return QStringLiteral("idle");
}

} // namespace unsignedhx::Convert
