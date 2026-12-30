#include "app/Public/Models/PageFixtures.h"

#include <algorithm>

#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QTimer>

#include "app/Public/Bridge/BridgeSupport.h"

namespace unsignedhx {

namespace {
    /** The installed document (GUI thread only: the preview and the QML tests are single-threaded here). */
    struct FixtureState {
        bool bInstalled = false;
        QJsonObject Document;
        int Requests = 0;
        /** When each `cached` page was "saved": fixed per install, so a reopened page matches its session copy. */
        QHash<QString, qint64> Stamps;
    };
    FixtureState& State() {
        static FixtureState Instance;
        return Instance;
    }

    ShelfPage PageOf(const QJsonValue& Value) {
        if (!Value.isObject()) {
            return {};
        }
        const QByteArray Bytes = QJsonDocument(Value.toObject()).toJson(QJsonDocument::Compact);
        const nlohmann::json Json = nlohmann::json::parse(Bytes.constData(), Bytes.constData() + Bytes.size(), nullptr, false);
        return Json.is_discarded() ? ShelfPage{} : ShelfPageFromJson(Json);
    }
    int DelayMs() {
        return std::clamp(State().Document.value("delayMs").toInt(350), 0, 10000);
    }
    bool Fails(const QString& Key) {
        return State().Document.value("fail").toArray().contains(QJsonValue(Key));
    }
    /** Runs Work after the fixture delay on the GUI thread (a reply never arrives inside the call that asked). */
    void Later(std::function<void()> Work) {
        ++State().Requests;
        QTimer::singleShot(DelayMs(), QCoreApplication::instance(), std::move(Work));
    }

    QStringList Words(const QString& Text) {
        return Text.toCaseFolded().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    }
    bool Matches(const QStringList& QueryWords, const QString& Haystack) {
        const QString Folded = Haystack.toCaseFolded();
        for (const QString& Word : QueryWords) {
            if (!Folded.contains(Word)) {
                return false;
            }
        }
        return true;
    }
    QString ArtistNames(const std::vector<ArtistRef>& Artists) {
        QString Out;
        for (const ArtistRef& A : Artists) {
            Out += Q(A.Name) + QLatin1Char(' ');
        }
        return Out;
    }
    QString TextOf(const Card& C) {
        return Q(C.Title) + QLatin1Char(' ') + Q(C.Subtitle) + QLatin1Char(' ') + ArtistNames(C.Artists);
    }
    QString TextOf(const Track& T) {
        return Q(T.Title) + QLatin1Char(' ') + ArtistNames(T.Artists) + Q(T.Album.Name);
    }

    /** The search page for Query, filtered to the shelf a chip names; the top result for an unfiltered search. */
    std::pair<ShelfPage, std::optional<Card>> SearchPage(const QString& Query, const QString& ChipParams) {
        ShelfPage Page = PageOf(State().Document.value("search"));
        const QStringList QueryWords = Words(Query);
        QString ChipLabel;
        for (const auto& [Label, Params] : Page.Chips) {
            if (!ChipParams.isEmpty() && Q(Params) == ChipParams) {
                ChipLabel = Q(Label);
            }
        }
        std::vector<Shelf> Kept;
        for (Shelf& S : Page.Shelves) {
            if (!ChipLabel.isEmpty() && Q(S.Title).compare(ChipLabel, Qt::CaseInsensitive) != 0) {
                continue;
            }
            std::erase_if(S.Cards, [&](const Card& C) { return !Matches(QueryWords, TextOf(C)); });
            std::erase_if(S.Tracks, [&](const Track& T) { return !Matches(QueryWords, TextOf(T)); });
            if (!S.Cards.empty() || !S.Tracks.empty()) {
                Kept.push_back(std::move(S));
            }
        }
        Page.Shelves = std::move(Kept);
        std::optional<Card> Top;
        if (ChipLabel.isEmpty()) {
            for (const Shelf& S : Page.Shelves) {
                if (!S.Cards.empty() && (!Top || S.Cards.front().Kind == ItemKind::Artist)) {
                    Top = S.Cards.front();
                    if (Top->Kind == ItemKind::Artist) {
                        break;
                    }
                }
            }
        }
        if (Page.Shelves.empty()) {
            Page.Chips.clear(); // YouTube Music shows no filters for a search with no results
        }
        return {std::move(Page), std::move(Top)};
    }
} // namespace

void PageFixtures::Install(const QJsonObject& Document) {
    State().Document = Document;
    State().bInstalled = true;
    State().Requests = 0;
    State().Stamps.clear();
}

bool PageFixtures::InstallFile(const QString& Path) {
    QFile File(Path);
    if (!File.open(QIODevice::ReadOnly)) {
        return false;
    }
    QJsonParseError Error{};
    const QJsonDocument Document = QJsonDocument::fromJson(File.readAll(), &Error);
    if (Error.error != QJsonParseError::NoError || !Document.isObject()) {
        return false;
    }
    Install(Document.object());
    return true;
}

void PageFixtures::Clear() {
    State() = FixtureState{};
}

bool PageFixtures::Active() {
    return State().bInstalled && AppContext::GetEngine() == nullptr;
}

int PageFixtures::RequestCount() {
    return State().Requests;
}

void PageFixtures::Browse(const QString& Key, const QString& Params, const QString& Continuation, const bool bSearch,
                          std::function<void(Result<ShelfPage>, std::optional<Card>)> Done) {
    if (bSearch) {
        const bool bFail = Fails(QStringLiteral("search"));
        Later([Key, Params, bFail, Done = std::move(Done)] {
            if (bFail) {
                Done(MakeError(ErrorCode::NetworkUnavailable, "You're offline"), std::nullopt);
                return;
            }
            auto [Page, Top] = SearchPage(Key, Params);
            Done(std::move(Page), std::move(Top));
        });
        return;
    }
    const QJsonObject Browses = State().Document.value("browse").toObject();
    QJsonValue Found;
    if (!Continuation.isEmpty()) {
        Found = State().Document.value("continuations").toObject().value(Continuation);
    } else {
        Found = Browses.value(Params.isEmpty() ? Key : Key + QLatin1Char('|') + Params);
        if (Found.isUndefined() && !Params.isEmpty()) {
            Found = Browses.value(Key); // a chip with no page of its own: the unfiltered page
        }
        if (Found.isUndefined()) {
            Found = Browses.value(QStringLiteral("*"));
        }
    }
    const bool bFail = Fails(QStringLiteral("browse:") + Key);
    Later([Found, bFail, Done = std::move(Done)] {
        if (bFail || !Found.isObject()) {
            Done(MakeError(bFail ? ErrorCode::NetworkUnavailable : ErrorCode::NotFound, bFail ? "You're offline" : "No such page"), std::nullopt);
            return;
        }
        Done(PageOf(Found), std::nullopt);
    });
}

std::optional<CachedShelfPage> PageFixtures::Cached(const QString& BrowseId, const QString& Params) {
    if (!Active()) {
        return std::nullopt;
    }
    const QString Key = Params.isEmpty() ? BrowseId : BrowseId + QLatin1Char('|') + Params;
    if (!State().Document.value("cached").toArray().contains(QJsonValue(Key))) {
        return std::nullopt;
    }
    const QJsonValue Page = State().Document.value("browse").toObject().value(Key);
    if (!Page.isObject()) {
        return std::nullopt;
    }
    QHash<QString, qint64>& Stamps = State().Stamps;
    if (!Stamps.contains(Key)) {
        const qint64 Age = State().Document.value("cachedAgeMs").toInteger(10 * 60 * 1000);
        Stamps.insert(Key, QDateTime::currentMSecsSinceEpoch() - Age);
    }
    return CachedShelfPage{PageOf(Page), Stamps.value(Key)};
}

void PageFixtures::Suggest(const QString& Prefix, std::function<void(Result<std::vector<std::string>>)> Done) {
    const QJsonArray All = State().Document.value("suggestions").toArray();
    const QString Folded = Prefix.simplified().toCaseFolded();
    std::vector<std::string> Out;
    for (const QJsonValue& Value : All) {
        const QString Text = Value.toString();
        if (!Folded.isEmpty() && Text.toCaseFolded().contains(Folded)) {
            Out.push_back(S(Text));
        }
    }
    Later([Out = std::move(Out), Done = std::move(Done)]() mutable { Done(std::move(Out)); });
}

std::vector<LibraryHit> PageFixtures::LibraryMatches(const std::string& Query) {
    std::vector<LibraryHit> Out;
    const QStringList QueryWords = Words(Q(Query));
    if (QueryWords.isEmpty()) {
        return Out;
    }
    for (const QJsonValue& Value : State().Document.value("library").toArray()) {
        const QByteArray Bytes = QJsonDocument(Value.toObject()).toJson(QJsonDocument::Compact);
        const nlohmann::json Json = nlohmann::json::parse(Bytes.constData(), Bytes.constData() + Bytes.size(), nullptr, false);
        if (Json.is_discarded()) {
            continue;
        }
        Track Song = TrackFromJson(Json);
        if (Matches(QueryWords, TextOf(Song))) {
            Out.push_back(LibraryHit{std::move(Song), "LM", static_cast<int>(Out.size()), 1.0});
        }
    }
    return Out;
}

} // namespace unsignedhx
