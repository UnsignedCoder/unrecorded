// LinkIntake and LinkInbox (ROADMAP 14.2.4, ADR-0320): what the app does with a link or shared
// text from another app. Plus the corpus run: every input in tests/fuzz/corpus/links, and
// seeded mutations of them, must keep the parser's invariants.

#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QtTest>

#include <random>
#include <thread>

#include "app/Public/Platform/LinkInbox.h"
#include "app/Public/Platform/LinkIntake.h"
#include "app/Public/Platform/LinkRouter.h"

using namespace unsignedhx;

namespace {
    QVariantMap Share(const QString& Text) { return LinkIntake::Decide(LinkIntake::Source::Share, Text); }
    QVariantMap View(const QString& Text) { return LinkIntake::Decide(LinkIntake::Source::View, Text); }
    QString Kind(const QVariantMap& Action) { return Action.value(QStringLiteral("kind")).toString(); }

    /** The corpus inputs, as raw bytes (some are not valid UTF-8 on purpose after mutation). */
    QList<QByteArray> LoadCorpus() {
        QList<QByteArray> Out;
        const QDir Dir(QStringLiteral(YTM_LINK_CORPUS_DIR));
        for (const QString& Name : Dir.entryList(QDir::Files, QDir::Name)) {
            QFile File(Dir.filePath(Name));
            if (File.open(QIODevice::ReadOnly)) {
                Out.push_back(File.readAll());
            }
        }
        return Out;
    }

    /** Returns an empty string if the action keeps every invariant, else what broke. */
    QString CheckInvariants(const QString& Input, const QVariantMap& Action) {
        static const QStringList Kinds{QStringLiteral("route"), QStringLiteral("play"), QStringLiteral("jam"), QStringLiteral("search"), QStringLiteral("refused")};
        static const QStringList Pages{QStringLiteral("playlist"), QStringLiteral("album"), QStringLiteral("artist"), QStringLiteral("browse"),
                                       QStringLiteral("home"),     QStringLiteral("explore"), QStringLiteral("charts"), QStringLiteral("library"),
                                       QStringLiteral("history")};
        const QString K = Kind(Action);
        if (!Kinds.contains(K)) {
            return QStringLiteral("unknown kind ") + K;
        }
        if (K == QLatin1String("play")) {
            if (!LinkRouter::IsVideoId(Action.value(QStringLiteral("videoId")).toString())) {
                return QStringLiteral("bad video id");
            }
            const QString List = Action.value(QStringLiteral("playlistId")).toString();
            if (!List.isEmpty() && !LinkRouter::IsPlaylistId(List)) {
                return QStringLiteral("bad playlist id");
            }
        } else if (K == QLatin1String("jam")) {
            if (!LinkRouter::IsJamToken(Action.value(QStringLiteral("joinToken")).toString())) {
                return QStringLiteral("bad jam token");
            }
        } else if (K == QLatin1String("route")) {
            if (!Pages.contains(Action.value(QStringLiteral("page")).toString())) {
                return QStringLiteral("unexpected page");
            }
            const QVariantMap Props = Action.value(QStringLiteral("props")).toMap();
            for (auto It = Props.cbegin(); It != Props.cend(); ++It) {
                const QString Value = It.value().toString();
                for (const QChar C : Value) {
                    const char16_t U = C.unicode();
                    if (!((U >= u'a' && U <= u'z') || (U >= u'A' && U <= u'Z') || (U >= u'0' && U <= u'9') || U == u'_' || U == u'-')) {
                        return QStringLiteral("route prop with a character outside the id set");
                    }
                }
            }
        } else if (K == QLatin1String("search")) {
            const QString Text = Action.value(QStringLiteral("text")).toString();
            if (Text.isEmpty() || Text.size() > LinkIntake::MaxSearchLength) {
                return QStringLiteral("search text empty or too long");
            }
            for (qsizetype I = 0; I < Text.size(); ++I) {
                const QChar C = Text.at(I);
                const QChar::Category Cat = C.category();
                if (Cat == QChar::Other_Control || Cat == QChar::Other_Format || (C.isSpace() && C != u' ')) {
                    return QStringLiteral("control, format or non-space whitespace in search text");
                }
                if (C.isHighSurrogate() && (I + 1 >= Text.size() || !Text.at(I + 1).isLowSurrogate())) {
                    return QStringLiteral("lone surrogate in search text");
                }
                if (C.isLowSurrogate() && (I == 0 || !Text.at(I - 1).isHighSurrogate())) {
                    return QStringLiteral("lone surrogate in search text");
                }
            }
            if (Text.startsWith(u' ') || Text.endsWith(u' ') || Text.contains(QStringLiteral("  "))) {
                return QStringLiteral("search text not collapsed");
            }
        } else if (Action.value(QStringLiteral("reason")).toString().contains(Input.trimmed()) && Input.trimmed().size() > 8) {
            return QStringLiteral("the refusal reason echoes the input");
        }
        const QString Link = LinkIntake::ExtractSharedLink(Input);
        if (!Link.isEmpty() && (!Input.contains(Link) || !LinkRouter::LooksLikeLink(Link))) {
            return QStringLiteral("extracted link isn't a substring that looks like ours");
        }
        return {};
    }
} // namespace

class LinkIntakeTests : public QObject {
    Q_OBJECT

private slots:
    void ViewLinksUseTheStrictParser() {
        QVariantMap Play = View(QStringLiteral("unrecorded://watch?v=dQw4w9WgXcQ"));
        QCOMPARE(Kind(Play), QStringLiteral("play"));
        QCOMPARE(Play.value("videoId").toString(), QStringLiteral("dQw4w9WgXcQ"));

        QVariantMap Jam = View(QStringLiteral("unrecorded://jam/AbCdEfGhIjKlMnOpQrStUv"));
        QCOMPARE(Kind(Jam), QStringLiteral("jam"));
        QCOMPARE(Jam.value("joinToken").toString(), QStringLiteral("AbCdEfGhIjKlMnOpQrStUv"));

        QVariantMap Album = View(QStringLiteral("unrecorded://browse/MPREb_4pL8gzRtw1p"));
        QCOMPARE(Kind(Album), QStringLiteral("route"));
        QCOMPARE(Album.value("page").toString(), QStringLiteral("album"));
        QCOMPARE(Album.value("props").toMap().value("browseId").toString(), QStringLiteral("MPREb_4pL8gzRtw1p"));

        QCOMPARE(Kind(View(QStringLiteral("unrecorded://playlist?list=PLabc"))), QStringLiteral("route"));
        // A VIEW is the URI alone: text around it is not searched for a link.
        QCOMPARE(Kind(View(QStringLiteral("hello unrecorded://watch?v=dQw4w9WgXcQ"))), QStringLiteral("refused"));
        QCOMPARE(Kind(View(QStringLiteral("unrecorded://settings"))), QStringLiteral("refused"));
        QCOMPARE(Kind(View(QString())), QStringLiteral("refused"));
        // A refusal names the rule, not the link.
        const QVariantMap Refused = View(QStringLiteral("unrecorded://watch?v=secretsecret1"));
        QCOMPARE(Kind(Refused), QStringLiteral("refused"));
        QVERIFY(!Refused.value("reason").toString().contains(QStringLiteral("secret")));
    }

    void SharedTextFindsTheFirstLinkOfOurs() {
        QCOMPARE(LinkIntake::ExtractSharedLink(QStringLiteral("Check out \"X\" on YouTube Music: https://music.youtube.com/watch?v=dQw4w9WgXcQ&si=AbC_d-1")),
                 QStringLiteral("https://music.youtube.com/watch?v=dQw4w9WgXcQ&si=AbC_d-1"));
        QCOMPARE(LinkIntake::ExtractSharedLink(QStringLiteral("Listen (https://music.youtube.com/playlist?list=PLabc).")),
                 QStringLiteral("https://music.youtube.com/playlist?list=PLabc"));
        QCOMPARE(LinkIntake::ExtractSharedLink(QStringLiteral("Song:https://youtu.be/dQw4w9WgXcQ")), QStringLiteral("https://youtu.be/dQw4w9WgXcQ"));
        QCOMPARE(LinkIntake::ExtractSharedLink(QStringLiteral("\u201chttps://youtu.be/dQw4w9WgXcQ\u201d")), QStringLiteral("https://youtu.be/dQw4w9WgXcQ"));
        // A foreign link first: skipped, ours after it wins.
        QCOMPARE(LinkIntake::ExtractSharedLink(QStringLiteral("https://open.spotify.com/track/x and https://music.youtube.com/browse/MPREb_4pL8gzRtw1p")),
                 QStringLiteral("https://music.youtube.com/browse/MPREb_4pL8gzRtw1p"));
        // Inside another URL: not a link of its own.
        QCOMPARE(LinkIntake::ExtractSharedLink(QStringLiteral("https://evil.example/?u=https://music.youtube.com/watch?v=dQw4w9WgXcQ")), QString());
        QCOMPARE(LinkIntake::ExtractSharedLink(QStringLiteral("daft punk")), QString());

        QVariantMap Play = Share(QStringLiteral("Check out this song: https://music.youtube.com/watch?v=dQw4w9WgXcQ&list=RDAMVMdQw4w9WgXcQ"));
        QCOMPARE(Kind(Play), QStringLiteral("play"));
        QCOMPARE(Play.value("playlistId").toString(), QStringLiteral("RDAMVMdQw4w9WgXcQ"));
        QCOMPARE(Kind(Share(QStringLiteral("Join my Jam! unrecorded://jam/AbCdEfGhIjKlMnOpQrStUv"))), QStringLiteral("jam"));
        // Two links: the first counts.
        QCOMPARE(Kind(Share(QStringLiteral("unrecorded://jam/AbCdEfGhIjKlMnOpQrStUv https://music.youtube.com/watch?v=dQw4w9WgXcQ"))), QStringLiteral("jam"));
        // Looks like ours but fails the parse: refused, not searched.
        QCOMPARE(Kind(Share(QStringLiteral("see https://music.youtube.com/watch?v=short"))), QStringLiteral("refused"));
        // A look-alike host isn't ours at all: the text is a search suggestion, never a link.
        QCOMPARE(Kind(Share(QStringLiteral("look https://music.youtube.com.evil.example/watch?v=dQw4w9WgXcQ"))), QStringLiteral("search"));
    }

    void SharedTextWithoutALinkIsASearchSuggestion() {
        QVariantMap Search = Share(QStringLiteral("  daft punk\n\naround   the world "));
        QCOMPARE(Kind(Search), QStringLiteral("search"));
        QCOMPARE(Search.value("text").toString(), QStringLiteral("daft punk around the world"));
        // Bidi overrides, zero-width and control characters go.
        QCOMPARE(LinkIntake::SearchSuggestion(QStringLiteral("Queen\u202E\u200B\u0007 live")), QStringLiteral("Queen live"));
        // Emoji (surrogate pairs) survive; the cap never splits one.
        QCOMPARE(LinkIntake::SearchSuggestion(QStringLiteral("\U0001F3B5 lo-fi")), QStringLiteral("\U0001F3B5 lo-fi"));
        const QString Long = QString(LinkIntake::MaxSearchLength - 1, u'a') + QStringLiteral("\U0001F3B5");
        QCOMPARE(LinkIntake::SearchSuggestion(Long).size(), LinkIntake::MaxSearchLength - 1);
        QCOMPARE(Kind(Share(QStringLiteral("\u200B\u200B"))), QStringLiteral("refused"));
        QCOMPARE(Kind(Share(QStringLiteral("   "))), QStringLiteral("refused"));
        QVERIFY(LinkIntake::SearchSuggestion(QString(100000, u'x')).size() == LinkIntake::MaxSearchLength);
    }

    void InboxWaitsForTheShell() {
        LinkInbox& Inbox = LinkInbox::Instance();
        Inbox.reset();
        QSignalSpy Spy(&Inbox, &LinkInbox::linkAction);
        for (int I = 0; I < LinkInbox::MaxPending + 2; ++I) {
            Inbox.deliver(QStringLiteral("view"), QStringLiteral("unrecorded://browse/MPREb_4pL8gzRtw1p"));
        }
        Inbox.deliver(QStringLiteral("share"), QStringLiteral("daft punk"));
        QCOMPARE(Spy.count(), 0);
        QCOMPARE(Inbox.GetPending(), LinkInbox::MaxPending); // oldest dropped
        Inbox.ready();
        QCOMPARE(Spy.count(), LinkInbox::MaxPending);
        QCOMPARE(Kind(Spy.last().first().toMap()), QStringLiteral("search")); // the newest is kept, in order
        Inbox.deliver(QStringLiteral("other"), QStringLiteral("unrecorded://browse/MPREb_4pL8gzRtw1p"));
        QCOMPARE(Kind(Spy.last().first().toMap()), QStringLiteral("refused")); // unknown source
        QCOMPARE(Inbox.GetPending(), 0);

        // Post() from another thread arrives on the GUI thread.
        Spy.clear();
        std::thread([] { LinkInbox::Post(QStringLiteral("view"), QStringLiteral("unrecorded://jam/AbCdEfGhIjKlMnOpQrStUv")); }).join();
        QTRY_COMPARE(Spy.count(), 1);
        QCOMPARE(Kind(Spy.first().first().toMap()), QStringLiteral("jam"));
        Inbox.reset();
    }

    /** Every corpus input, as a VIEW and as shared text, keeps the invariants. */
    void CorpusKeepsTheInvariants() {
        const QList<QByteArray> Corpus = LoadCorpus();
        QVERIFY2(Corpus.size() >= 50, "the link corpus is missing");
        int Accepted = 0;
        for (const QByteArray& Bytes : Corpus) {
            const QString Input = QString::fromUtf8(Bytes);
            for (const LinkIntake::Source From : {LinkIntake::Source::View, LinkIntake::Source::Share}) {
                const QVariantMap Action = LinkIntake::Decide(From, Input);
                const QString Broken = CheckInvariants(Input, Action);
                QVERIFY2(Broken.isEmpty(), qPrintable(Broken + QStringLiteral(": ") + Input));
                Accepted += Kind(Action) != QLatin1String("refused") ? 1 : 0;
            }
        }
        QVERIFY(Accepted > 20);
    }

    /** Seeded mutations of the corpus (bytes flipped, inserted, deleted, spliced): no crash, invariants hold. */
    void MutatedCorpusKeepsTheInvariants() {
        const QList<QByteArray> Corpus = LoadCorpus();
        QVERIFY(!Corpus.isEmpty());
        std::mt19937 Rng(0x14204u);
        const QByteArray Interesting = QByteArrayLiteral(" \t\r\n\"'\\%/?&=#@:.()<>[]-_\x00\x7f\xe2\x80\xae\xf0\x9f");
        const int Rounds = 20000;
        for (int Round = 0; Round < Rounds; ++Round) {
            QByteArray Data = Corpus.at(static_cast<qsizetype>(Rng() % Corpus.size()));
            const int Steps = 1 + static_cast<int>(Rng() % 4);
            for (int Step = 0; Step < Steps; ++Step) {
                const auto Pos = Data.isEmpty() ? 0 : static_cast<qsizetype>(Rng() % (Data.size() + 1));
                switch (Rng() % 5) {
                    case 0: if (!Data.isEmpty() && Pos < Data.size()) Data[Pos] = static_cast<char>(Rng() & 0xff); break;
                    case 1: Data.insert(Pos, Interesting.at(static_cast<qsizetype>(Rng() % Interesting.size()))); break;
                    case 2: Data.remove(Pos, static_cast<qsizetype>(Rng() % 8)); break;
                    case 3: Data.insert(Pos, Data.mid(static_cast<qsizetype>(Rng() % (Data.size() + 1)), static_cast<qsizetype>(Rng() % 16))); break;
                    default: Data.insert(Pos, Corpus.at(static_cast<qsizetype>(Rng() % Corpus.size())).left(static_cast<qsizetype>(Rng() % 64))); break;
                }
            }
            const QString Input = QString::fromUtf8(Data);
            for (const LinkIntake::Source From : {LinkIntake::Source::View, LinkIntake::Source::Share}) {
                const QString Broken = CheckInvariants(Input, LinkIntake::Decide(From, Input));
                if (!Broken.isEmpty()) {
                    QFAIL(qPrintable(QStringLiteral("round %1: %2: %3").arg(Round).arg(Broken, QString::fromLatin1(Data.toPercentEncoding()))));
                }
            }
        }
    }
};

QTEST_GUILESS_MAIN(LinkIntakeTests)
#include "LinkIntakeTests.moc"
