#include "app/Public/Platform/LinkRouter.h"

#include <QStringList>

namespace unsignedhx {

namespace {
    /** [A-Za-z0-9_-] only, Min..Max characters. */
    bool IsIdText(const QString& Text, const qsizetype Min, const qsizetype Max) {
        if (Text.size() < Min || Text.size() > Max) {
            return false;
        }
        for (const QChar C : Text) {
            const char16_t U = C.unicode();
            const bool bOk = (U >= u'a' && U <= u'z') || (U >= u'A' && U <= u'Z') || (U >= u'0' && U <= u'9') || U == u'_' || U == u'-';
            if (!bOk) {
                return false;
            }
        }
        return true;
    }

    /** The query as key → value, or false if a key repeats among the ones we read. */
    bool ParseQuery(const QString& Query, QVariantMap& Out) {
        static const QStringList Watched{QStringLiteral("v"), QStringLiteral("list")};
        if (Query.isEmpty()) {
            return true;
        }
        for (const QString& Pair : Query.split(u'&', Qt::SkipEmptyParts)) {
            const qsizetype Eq = Pair.indexOf(u'=');
            const QString Key = Eq < 0 ? Pair : Pair.left(Eq);
            const QString Value = Eq < 0 ? QString() : Pair.mid(Eq + 1);
            if (Watched.contains(Key) && Out.contains(Key)) {
                return false; // v=a&v=b: refuse rather than guess which one the user meant
            }
            Out.insert(Key, Value);
        }
        return true;
    }

    /** The parts of a link once the scheme and host are known. */
    struct Parts {
        /** Lower-case host ("music.youtube.com", "youtu.be"), or the unrecorded:// pseudo host. */
        QString Host;
        /** Path without the query, with a leading "/" and no trailing "/". */
        QString Path;
        /** Raw query (after "?", before "#"). */
        QString Query;
        /** It came in through unrecorded://. */
        bool bOwnScheme = false;
    };

    Result<Parts> Split(const QString& Text) {
        const qsizetype SchemeEnd = Text.indexOf(QStringLiteral("://"));
        if (SchemeEnd <= 0) {
            return MakeError(ErrorCode::InvalidArgument, "not a link");
        }
        const QString Scheme = Text.left(SchemeEnd).toLower();
        QString Rest = Text.mid(SchemeEnd + 3);
        if (const qsizetype Hash = Rest.indexOf(u'#'); Hash >= 0) {
            Rest.truncate(Hash); // fragments carry nothing we use
        }
        Parts Out;
        QString Authority;
        if (Scheme == QLatin1String(LinkRouter::Scheme)) {
            // unrecorded://watch?v=...: the first segment is the route, the rest its path.
            Out.bOwnScheme = true;
            Out.Host = QStringLiteral("unrecorded");
            Authority = QString();
        } else if (Scheme == QLatin1String("https") || Scheme == QLatin1String("http")) {
            const qsizetype End = [&] {
                qsizetype Best = Rest.size();
                for (const QChar Stop : {u'/', u'?'}) {
                    if (const qsizetype At = Rest.indexOf(Stop); At >= 0 && At < Best) {
                        Best = At;
                    }
                }
                return Best;
            }();
            Authority = Rest.left(End).toLower();
            Rest = Rest.mid(End);
            if (Authority.contains(u'@')) {
                return MakeError(ErrorCode::InvalidArgument, "links with a user name are refused");
            }
            if (Authority.contains(u':')) {
                return MakeError(ErrorCode::InvalidArgument, "links with a port are refused");
            }
            static const QStringList Hosts{QStringLiteral("music.youtube.com"), QStringLiteral("youtube.com"), QStringLiteral("www.youtube.com"),
                                           QStringLiteral("m.youtube.com"), QStringLiteral("youtu.be")};
            if (!Hosts.contains(Authority)) {
                return MakeError(ErrorCode::InvalidArgument, "host not allowed");
            }
            Out.Host = Authority;
        } else {
            return MakeError(ErrorCode::InvalidArgument, "scheme not allowed");
        }
        const qsizetype QueryAt = Rest.indexOf(u'?');
        Out.Path = QueryAt < 0 ? Rest : Rest.left(QueryAt);
        Out.Query = QueryAt < 0 ? QString() : Rest.mid(QueryAt + 1);
        if (!Out.Path.startsWith(u'/')) {
            Out.Path.prepend(u'/');
        }
        while (Out.Path.size() > 1 && Out.Path.endsWith(u'/')) {
            Out.Path.chop(1);
        }
        if (Out.Path.contains(QStringLiteral("//")) || Out.Path.contains(u'%') || Out.Path.contains(QStringLiteral("/."))) {
            return MakeError(ErrorCode::InvalidArgument, "path not allowed");
        }
        return Out;
    }
} // namespace

QVariantMap LinkTarget::ToRoute() const {
    switch (Type) {
        case Kind::Playlist: return {{QStringLiteral("page"), QStringLiteral("playlist")}, {QStringLiteral("props"), QVariantMap{{QStringLiteral("playlistId"), PlaylistId}}}};
        case Kind::Album: return {{QStringLiteral("page"), QStringLiteral("album")}, {QStringLiteral("props"), QVariantMap{{QStringLiteral("browseId"), BrowseId}}}};
        case Kind::Artist: return {{QStringLiteral("page"), QStringLiteral("artist")}, {QStringLiteral("props"), QVariantMap{{QStringLiteral("channelId"), BrowseId}}}};
        case Kind::Browse: {
            // The landing pages have their own routes.
            if (BrowseId == QLatin1String("FEmusic_home")) {
                return {{QStringLiteral("page"), QStringLiteral("home")}, {QStringLiteral("props"), QVariantMap{}}};
            }
            if (BrowseId == QLatin1String("FEmusic_explore")) {
                return {{QStringLiteral("page"), QStringLiteral("explore")}, {QStringLiteral("props"), QVariantMap{}}};
            }
            if (BrowseId == QLatin1String("FEmusic_charts")) {
                return {{QStringLiteral("page"), QStringLiteral("charts")}, {QStringLiteral("props"), QVariantMap{}}};
            }
            if (BrowseId.startsWith(QLatin1String("FEmusic_library")) || BrowseId.startsWith(QLatin1String("FEmusic_liked"))) {
                return {{QStringLiteral("page"), QStringLiteral("library")}, {QStringLiteral("props"), QVariantMap{}}};
            }
            if (BrowseId == QLatin1String("FEmusic_history")) {
                return {{QStringLiteral("page"), QStringLiteral("history")}, {QStringLiteral("props"), QVariantMap{}}};
            }
            return {{QStringLiteral("page"), QStringLiteral("browse")},
                    {QStringLiteral("props"), QVariantMap{{QStringLiteral("browseId"), BrowseId}, {QStringLiteral("browseParams"), QString()}}}};
        }
        case Kind::Play:
        case Kind::Jam:
            return {};
    }
    return {};
}

QString LinkTarget::KindName() const {
    switch (Type) {
        case Kind::Play: return QStringLiteral("play");
        case Kind::Playlist: return QStringLiteral("playlist");
        case Kind::Album: return QStringLiteral("album");
        case Kind::Artist: return QStringLiteral("artist");
        case Kind::Browse: return QStringLiteral("browse");
        case Kind::Jam: return QStringLiteral("jam");
    }
    return QStringLiteral("browse");
}

bool LinkRouter::IsVideoId(const QString& Id) { return IsIdText(Id, 11, 11); }

bool LinkRouter::IsPlaylistId(const QString& Id) { return IsIdText(Id, 2, 80); }

bool LinkRouter::IsChannelId(const QString& Id) { return Id.startsWith(QLatin1String("UC")) && IsIdText(Id, 24, 24); }

bool LinkRouter::IsBrowseId(const QString& Id) {
    static const QStringList Prefixes{QStringLiteral("MPRE"), QStringLiteral("MPLA"), QStringLiteral("MPAD"), QStringLiteral("VL"),
                                      QStringLiteral("UC"),   QStringLiteral("FE"),   QStringLiteral("MPSP")};
    if (!IsIdText(Id, 3, 80)) {
        return false;
    }
    for (const QString& Prefix : Prefixes) {
        if (Id.startsWith(Prefix) && Id.size() > Prefix.size()) {
            return true;
        }
    }
    return false;
}

bool LinkRouter::IsJamToken(const QString& Token) {
    if (Token.size() == 32) {
        for (const QChar C : Token) {
            const char16_t U = C.unicode();
            if (!((U >= u'0' && U <= u'9') || (U >= u'a' && U <= u'f') || (U >= u'A' && U <= u'F'))) {
                return false;
            }
        }
        return true;
    }
    return IsIdText(Token, 22, 22);
}

bool LinkRouter::LooksLikeLink(const QString& Text) {
    const QString T = Text.trimmed().toLower();
    if (T.startsWith(QLatin1String("unrecorded://"))) {
        return true;
    }
    for (const char* Prefix : {"https://music.youtube.com/", "https://youtube.com/", "https://www.youtube.com/", "https://m.youtube.com/", "https://youtu.be/",
                               "http://music.youtube.com/", "http://youtube.com/", "http://www.youtube.com/", "http://youtu.be/"}) {
        if (T.startsWith(QLatin1String(Prefix))) {
            return true;
        }
    }
    return false;
}

Result<LinkTarget> LinkRouter::Parse(const QString& Text) {
    const QString Link = Text.trimmed();
    if (Link.isEmpty()) {
        return MakeError(ErrorCode::InvalidArgument, "empty link");
    }
    if (Link.size() > MaxLinkLength) {
        return MakeError(ErrorCode::InvalidArgument, "link too long");
    }
    for (const QChar C : Link) {
        // Whitespace, quotes and control characters are how argument injection hides extra
        // flags inside a "URL" (the protocol-handler CVE pattern); none belong in our links.
        if (C.isSpace() || C.category() == QChar::Other_Control || C.category() == QChar::Other_Format || C == u'\\' || C == u'"' || C.unicode() > 0x7E) {
            return MakeError(ErrorCode::InvalidArgument, "link contains characters that aren't allowed");
        }
    }
    Result<Parts> Pieces = Split(Link);
    if (!Pieces) {
        return std::unexpected(Pieces.error());
    }
    const Parts& P = *Pieces;
    QVariantMap Query;
    if (!ParseQuery(P.Query, Query)) {
        return MakeError(ErrorCode::InvalidArgument, "a parameter appears twice");
    }
    const QStringList Segments = P.Path.split(u'/', Qt::SkipEmptyParts);
    LinkTarget Out;

    if (P.Host == QLatin1String("youtu.be")) {
        if (Segments.size() != 1 || !IsVideoId(Segments.first())) {
            return MakeError(ErrorCode::InvalidArgument, "not a video link");
        }
        Out.Type = LinkTarget::Kind::Play;
        Out.VideoId = Segments.first();
        return Out;
    }
    if (Segments.isEmpty()) {
        return MakeError(ErrorCode::InvalidArgument, "no page in the link");
    }
    const QString Route = Segments.first();
    if (Route == QLatin1String("watch") && Segments.size() == 1) {
        const QString VideoId = Query.value(QStringLiteral("v")).toString();
        if (!IsVideoId(VideoId)) {
            return MakeError(ErrorCode::InvalidArgument, "bad video id");
        }
        const QString List = Query.value(QStringLiteral("list")).toString();
        if (!List.isEmpty() && !IsPlaylistId(List)) {
            return MakeError(ErrorCode::InvalidArgument, "bad playlist id");
        }
        Out.Type = LinkTarget::Kind::Play;
        Out.VideoId = VideoId;
        Out.PlaylistId = List;
        return Out;
    }
    if (Route == QLatin1String("playlist") && Segments.size() == 1) {
        const QString List = Query.value(QStringLiteral("list")).toString();
        if (!IsPlaylistId(List)) {
            return MakeError(ErrorCode::InvalidArgument, "bad playlist id");
        }
        Out.Type = LinkTarget::Kind::Playlist;
        Out.PlaylistId = List;
        return Out;
    }
    if (Route == QLatin1String("browse") && Segments.size() == 2) {
        const QString& Id = Segments.at(1);
        if (!IsBrowseId(Id)) {
            return MakeError(ErrorCode::InvalidArgument, "bad browse id");
        }
        Out.BrowseId = Id;
        if (Id.startsWith(QLatin1String("VL")) && IsPlaylistId(Id.mid(2))) {
            Out.Type = LinkTarget::Kind::Playlist;
            Out.PlaylistId = Id.mid(2);
            Out.BrowseId.clear();
        } else if (Id.startsWith(QLatin1String("MPRE"))) {
            Out.Type = LinkTarget::Kind::Album;
        } else if (IsChannelId(Id)) {
            Out.Type = LinkTarget::Kind::Artist;
        } else {
            Out.Type = LinkTarget::Kind::Browse;
        }
        return Out;
    }
    if (Route == QLatin1String("channel") && Segments.size() == 2) {
        if (!IsChannelId(Segments.at(1))) {
            return MakeError(ErrorCode::InvalidArgument, "bad channel id");
        }
        Out.Type = LinkTarget::Kind::Artist;
        Out.BrowseId = Segments.at(1);
        return Out;
    }
    if (Route == QLatin1String("jam") && P.bOwnScheme && Segments.size() == 2) {
        if (!IsJamToken(Segments.at(1))) {
            return MakeError(ErrorCode::InvalidArgument, "bad Jam link");
        }
        Out.Type = LinkTarget::Kind::Jam;
        Out.JamToken = Segments.at(1);
        return Out;
    }
    return MakeError(ErrorCode::InvalidArgument, "that kind of link isn't supported");
}

} // namespace unsignedhx
