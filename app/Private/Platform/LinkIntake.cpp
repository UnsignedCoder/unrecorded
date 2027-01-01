#include "app/Public/Platform/LinkIntake.h"

#include <algorithm>

#include "app/Public/Platform/LinkRouter.h"

namespace unsignedhx {

namespace {
    /** Characters text commonly puts right before a link ("(https://...", "Listen:https://..."). */
    bool OpensLink(const QChar C) {
        return C.isSpace() || C == u'(' || C == u'[' || C == u'<' || C == u'{' || C == u'"' || C == u'\'' || C == u':' || C == u',' || C == u';' ||
               C == u'>' || C.unicode() == 0x201C || C.unicode() == 0x2018 || C.unicode() == 0x00AB;
    }

    /** Trailing characters that belong to the sentence, not the link ("...watch?v=x)." or "...x”"). */
    bool TrailsLink(const QChar C) {
        if (C.unicode() < 0x80) {
            return !(C.isLetterOrNumber() || C == u'_' || C == u'-' || C == u'/' || C == u'=');
        }
        return true; // non-ASCII never belongs to one of our links (LinkRouter refuses it)
    }

    /** The action for a parsed target. */
    QVariantMap ActionFor(const LinkTarget& Target) {
        switch (Target.Type) {
            case LinkTarget::Kind::Play:
                return {{QStringLiteral("kind"), QStringLiteral("play")},
                        {QStringLiteral("videoId"), Target.VideoId},
                        {QStringLiteral("playlistId"), Target.PlaylistId}};
            case LinkTarget::Kind::Jam:
                return {{QStringLiteral("kind"), QStringLiteral("jam")}, {QStringLiteral("joinToken"), Target.JamToken}};
            case LinkTarget::Kind::Playlist:
            case LinkTarget::Kind::Album:
            case LinkTarget::Kind::Artist:
            case LinkTarget::Kind::Browse: {
                const QVariantMap Route = Target.ToRoute();
                return {{QStringLiteral("kind"), QStringLiteral("route")},
                        {QStringLiteral("linkKind"), Target.KindName()},
                        {QStringLiteral("page"), Route.value(QStringLiteral("page"))},
                        {QStringLiteral("props"), Route.value(QStringLiteral("props"))}};
            }
        }
        return {{QStringLiteral("kind"), QStringLiteral("refused")}, {QStringLiteral("reason"), QStringLiteral("unknown link kind")}};
    }

    QVariantMap Refused(const QString& Reason) {
        return {{QStringLiteral("kind"), QStringLiteral("refused")}, {QStringLiteral("reason"), Reason}};
    }

    QVariantMap ParseToAction(const QString& Link) {
        Result<LinkTarget> Target = LinkRouter::Parse(Link);
        if (!Target) {
            return Refused(QString::fromStdString(Target.error().Message));
        }
        return ActionFor(*Target);
    }
} // namespace

bool LinkIntake::SourceFromName(const QString& Name, Source& Out) {
    if (Name == QLatin1String("view")) {
        Out = Source::View;
        return true;
    }
    if (Name == QLatin1String("share")) {
        Out = Source::Share;
        return true;
    }
    return false;
}

QString LinkIntake::ExtractSharedLink(const QString& Input) {
    const QString Text = Input.left(MaxSharedText);
    static const QLatin1String Schemes[] = {QLatin1String("https://"), QLatin1String("http://"), QLatin1String("unrecorded://")};
    // Every place a scheme starts, in text order; the first one that looks like ours wins.
    for (qsizetype At = 0; At < Text.size(); ++At) {
        if (At > 0 && !OpensLink(Text.at(At - 1))) {
            continue; // inside another token ("evil.example/?u=https://music..."): not a link of its own
        }
        bool bScheme = false;
        for (const QLatin1String Scheme : Schemes) {
            if (Text.mid(At, Scheme.size()).compare(Scheme, Qt::CaseInsensitive) == 0) {
                bScheme = true;
                break;
            }
        }
        if (!bScheme) {
            continue;
        }
        qsizetype End = At;
        while (End < Text.size() && !Text.at(End).isSpace()) {
            ++End;
        }
        QString Token = Text.mid(At, End - At);
        while (!Token.isEmpty() && TrailsLink(Token.back())) {
            Token.chop(1);
        }
        if (LinkRouter::LooksLikeLink(Token)) {
            return Token;
        }
        At = End; // a foreign link: skip past it
    }
    return {};
}

QString LinkIntake::SearchSuggestion(const QString& Input) {
    const QString Text = Input.left(MaxSharedText);
    QString Out;
    Out.reserve(std::min<qsizetype>(Text.size(), MaxSearchLength));
    bool bSpace = false;
    for (qsizetype I = 0; I < Text.size(); ++I) {
        const QChar C = Text.at(I);
        if (C.isSpace()) {
            bSpace = !Out.isEmpty();
            continue;
        }
        const QChar::Category Cat = C.category();
        if (Cat == QChar::Other_Control || Cat == QChar::Other_Format || Cat == QChar::Other_PrivateUse || Cat == QChar::Other_NotAssigned) {
            continue;
        }
        const bool bPair = C.isHighSurrogate() && I + 1 < Text.size() && Text.at(I + 1).isLowSurrogate();
        if (C.isSurrogate() && !bPair) {
            continue; // a lone half of a pair
        }
        const qsizetype Need = (bSpace ? 1 : 0) + (bPair ? 2 : 1);
        if (Out.size() + Need > MaxSearchLength) {
            break;
        }
        if (bSpace) {
            Out += u' ';
            bSpace = false;
        }
        Out += C;
        if (bPair) {
            Out += Text.at(++I);
        }
    }
    return Out;
}

QVariantMap LinkIntake::Decide(const Source From, const QString& Text) {
    if (Text.trimmed().isEmpty()) {
        return Refused(QStringLiteral("nothing to open"));
    }
    if (From == Source::View) {
        return ParseToAction(Text);
    }
    if (const QString Link = ExtractSharedLink(Text); !Link.isEmpty()) {
        return ParseToAction(Link);
    }
    const QString Query = SearchSuggestion(Text);
    if (Query.isEmpty()) {
        return Refused(QStringLiteral("nothing to search for"));
    }
    return {{QStringLiteral("kind"), QStringLiteral("search")}, {QStringLiteral("text"), Query}};
}

} // namespace unsignedhx
