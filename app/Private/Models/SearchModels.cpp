#include "app/Public/Models/SearchModels.h"

#include <algorithm>
#include <mutex>
#include <unordered_map>

#include <QDateTime>
#include <QLocale>
#include <QPointer>
#include <QRegularExpression>
#include <QThreadPool>
#include <QTimeZone>

#include "app/Public/Bridge/BridgeSupport.h"
#include "app/Public/Models/PageFixtures.h"
#include "app/Public/Models/PageModels.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/Settings.h"
#include "engine/Public/Library/LibraryCache.h"

namespace unsignedhx {

namespace {
    constexpr int MaxRecent = 20;
    constexpr int MaxCached = 64;
    constexpr int MaxLibraryMatches = 4;
    constexpr const char* RecentKey = "search.recent";

    /** One writer for settings.json, so saves land in order and never on the GUI thread. */
    QThreadPool& WritePool() {
        static QThreadPool* Pool = [] {
            auto* P = new QThreadPool();
            P->setMaxThreadCount(1);
            return P;
        }();
        return *Pool;
    }

    /** Serialises our read-modify-write of settings.json. */
    std::mutex& SettingsMutex() {
        static std::mutex M;
        return M;
    }
} // namespace

// --- SearchSuggestionsModel ---

SearchSuggestionsModel::SearchSuggestionsModel(QObject* Parent) : QObject(Parent), SettingsFile(Paths::GetSettingsFile()) {
    Debounce.setSingleShot(true);
    Debounce.setInterval(250);
    connect(&Debounce, &QTimer::timeout, this, [this] { FetchLatest(); });
    if (Engine* E = AppContext::GetEngine()) {
        Fetch = [E](const QString& Prefix, std::function<void(Result<std::vector<std::string>>)> Done) { E->GetSearchSuggestions(S(Prefix), std::move(Done)); };
        LibrarySearch = [E](const std::string& Text) { return E->SearchLibrary(Text, {}, MaxLibraryMatches); };
    } else if (PageFixtures::Active()) { // the phone preview and the QML tests (ADR-0300)
        Fetch = [](const QString& Prefix, std::function<void(Result<std::vector<std::string>>)> Done) { PageFixtures::Suggest(Prefix, std::move(Done)); };
        LibrarySearch = [](const std::string& Text) { return PageFixtures::LibraryMatches(Text); };
    }
    LoadRecent();
}

SearchSuggestionsModel::SearchSuggestionsModel(FetchFn InFetch, std::filesystem::path InSettingsFile, QObject* Parent)
    : QObject(Parent), Fetch(std::move(InFetch)), SettingsFile(std::move(InSettingsFile)) {
    Debounce.setSingleShot(true);
    Debounce.setInterval(250);
    connect(&Debounce, &QTimer::timeout, this, [this] { FetchLatest(); });
    LoadRecent();
}

QString SearchSuggestionsModel::KeyOf(const QString& Text) {
    return Text.simplified().toCaseFolded();
}

void SearchSuggestionsModel::SetQuery(const QString& Value) {
    if (Query == Value) {
        return;
    }
    Query = Value;
    emit queryChanged();
    emit recentChanged(); // the filtered view changes

    // Library matches are local and instant: no debounce.
    QVariantList Matches;
    if (LibrarySearch && KeyOf(Query).size() >= 2) {
        for (const LibraryHit& Hit : LibrarySearch(S(Query.trimmed()))) {
            if (Matches.size() >= MaxLibraryMatches) {
                break;
            }
            QVariantMap Row = Convert::ToVariant(Hit.Song);
            Row.insert("playlistId", Q(Hit.PlaylistId));
            Matches.push_back(Row);
        }
    }
    if (Matches != LibraryMatches) {
        LibraryMatches = std::move(Matches);
        emit libraryMatchesChanged();
    }

    const QString Key = KeyOf(Query);
    if (Key.isEmpty()) {
        Debounce.stop();
        if (!Suggestions.isEmpty()) {
            Suggestions.clear();
            emit suggestionsChanged();
        }
        return;
    }
    if (Cache.contains(Key)) {
        Debounce.stop();
        ShowCached(Key);
        return;
    }
    Debounce.start(); // restarts on every keystroke
}

void SearchSuggestionsModel::ShowCached(const QString& Key) {
    const QStringList Cached = Cache.value(Key);
    if (Cached != Suggestions) {
        Suggestions = Cached;
        emit suggestionsChanged();
    }
}

void SearchSuggestionsModel::FetchLatest() {
    const QString Key = KeyOf(Query);
    if (Key.isEmpty()) {
        return;
    }
    if (Cache.contains(Key)) {
        ShowCached(Key);
        return;
    }
    if (bInFlight || !Fetch) {
        return; // the reply handler fetches whatever the text is by then
    }
    bInFlight = true;
    ++FetchCount;
    emit loadingChanged();
    Fetch(Key, [this, Self = QPointer<QObject>(this), Key](Result<std::vector<std::string>> R) {
        PostToGui(Self, [this, Key, R = std::move(R)] {
            bInFlight = false;
            emit loadingChanged();
            if (R) {
                QStringList List;
                for (const std::string& Text : *R) {
                    List << Q(Text);
                }
                if (!Cache.contains(Key)) {
                    CacheOrder << Key;
                    if (CacheOrder.size() > MaxCached) {
                        Cache.remove(CacheOrder.takeFirst());
                    }
                }
                Cache.insert(Key, List);
            } else {
                // Not a loop: at most one failed request per pause in typing.
                YTM_LOG(LogUI, Warning, "Search suggestions failed: {}", R.error().ToString());
            }
            const QString Now = KeyOf(Query);
            if (Now == Key) {
                if (R) {
                    ShowCached(Key);
                }
                return;
            }
            // The text moved on while we waited: fetch only the latest (never the prefixes in between),
            // unless the debounce is still counting (it will fetch when it fires).
            if (!Now.isEmpty() && !Debounce.isActive()) {
                FetchLatest();
            }
        });
    });
}

QStringList SearchSuggestionsModel::GetRecent() const {
    const QString Key = KeyOf(Query);
    if (Key.isEmpty()) {
        return Recent;
    }
    QStringList Out;
    for (const QString& R : Recent) {
        if (KeyOf(R).contains(Key) && KeyOf(R) != Key) {
            Out << R;
        }
    }
    return Out;
}

void SearchSuggestionsModel::addRecent(const QString& Text) {
    const QString Clean = Text.simplified().left(200);
    if (Clean.isEmpty()) {
        return;
    }
    Recent.removeIf([&](const QString& R) { return KeyOf(R) == KeyOf(Clean); });
    Recent.prepend(Clean);
    while (Recent.size() > MaxRecent) {
        Recent.removeLast();
    }
    emit recentChanged();
    PersistRecent();
}

void SearchSuggestionsModel::removeRecent(const QString& Text) {
    if (Recent.removeAll(Text) == 0) {
        return;
    }
    emit recentChanged();
    PersistRecent();
}

void SearchSuggestionsModel::clearRecent() {
    if (Recent.isEmpty()) {
        return;
    }
    Recent.clear();
    emit recentChanged();
    PersistRecent();
}

void SearchSuggestionsModel::LoadRecent() {
    if (SettingsFile.empty()) {
        return;
    }
    // A small file, read once at startup, as SkinManager and ThemeManager do.
    std::scoped_lock Lock(SettingsMutex());
    Settings Store;
    if (!Store.Load(SettingsFile)) {
        return;
    }
    for (const std::string& Item : Store.Get<std::vector<std::string>>(RecentKey, {})) {
        const QString Clean = Q(Item).simplified().left(200);
        if (!Clean.isEmpty() && Recent.size() < MaxRecent) {
            Recent << Clean;
        }
    }
}

void SearchSuggestionsModel::PersistRecent() const {
    if (SettingsFile.empty()) {
        return;
    }
    std::vector<std::string> Items;
    for (const QString& R : Recent) {
        Items.push_back(S(R));
    }
    WritePool().start([File = SettingsFile, Items = std::move(Items)] {
        std::scoped_lock Lock(SettingsMutex());
        Settings Store;
        (void)Store.Load(File); // keep every other key
        Store.Set<std::vector<std::string>>(RecentKey, Items);
        if (Result<void> Saved = Store.Save(); !Saved) {
            YTM_LOG(LogUI, Warning, "Couldn't save recent searches: {}", Saved.error().ToString());
        }
    });
}

void SearchSuggestionsModel::WaitForWrites() {
    WritePool().waitForDone();
}

// --- HistoryModel ---

namespace {
    QStringList HistoryRoleKeys() {
        QStringList Keys = TrackRoleKeys();
        Keys << "instanceId" << "startedAt" << "dayKey" << "dayLabel" << "timeLabel" << "completed" << "skipped" << "source";
        return Keys;
    }

    std::int64_t FloorDiv(const std::int64_t A, const std::int64_t B) {
        return A >= 0 ? A / B : -((-A + B - 1) / B);
    }

    bool IsVideoId(const std::string& Id) {
        static const QRegularExpression Pattern(QStringLiteral("^[A-Za-z0-9_-]{11}$"));
        return Pattern.match(Q(Id)).hasMatch();
    }
} // namespace

HistoryModel::HistoryModel(QObject* Parent) : VariantListModel(HistoryRoleKeys(), Parent), EngineRef(AppContext::GetEngine()) {
    ReloadSoon.setSingleShot(true);
    ReloadSoon.setInterval(1500); // the recorder writes on its own thread; give it a moment
    connect(&ReloadSoon, &QTimer::timeout, this, [this] { reload(); });
    if (EngineRef) {
        Engine* E = EngineRef;
        Loader = [E](int Limit, std::function<void(Result<std::vector<PlayRecord>>)> Done) { E->GetListeningHistory(Limit, std::move(Done)); };
        Deleter = [E](const QString& Id, std::function<void(Result<void>)> Done) {
            if (Id.isEmpty()) {
                E->ClearListeningHistory(std::move(Done));
            } else {
                E->DeleteHistoryPlay(S(Id), std::move(Done));
            }
        };
        Subscribe(EngineRef->Events());
    }
    reload();
    refreshImport();
}

void HistoryModel::ApplyImportStatus(const HistoryImportStatus& Status) {
    switch (Status.State) {
        case BackfillState::NotStarted: ImportState = QStringLiteral("notStarted"); break;
        case BackfillState::InProgress: ImportState = QStringLiteral("interrupted"); break;
        case BackfillState::Done:       ImportState = QStringLiteral("done"); break;
    }
    if (Status.bRunning) {
        ImportState = QStringLiteral("running");
    }
    ImportedCount = Status.Rows;
    emit importChanged();
}

void HistoryModel::refreshImport() {
    if (!EngineRef) {
        return;
    }
    EngineRef->GetHistoryImportStatus([this, Self = QPointer<QObject>(this)](Result<HistoryImportStatus> R) {
        PostToGui(Self, [this, R = std::move(R)] {
            if (R) {
                ApplyImportStatus(*R);
            }
        });
    });
}

void HistoryModel::importFromYouTube() {
    if (!EngineRef || ImportState == QStringLiteral("running") || ImportState == QStringLiteral("done")) {
        return;
    }
    ImportState = QStringLiteral("running");
    emit importChanged();
    EngineRef->ImportYouTubeHistory([this, Self = QPointer<QObject>(this)](Result<HistoryImportStatus> R) {
        PostToGui(Self, [this, R = std::move(R)] {
            if (R) {
                ApplyImportStatus(*R);
                emit importFinished(true, QStringLiteral("Imported %1 songs from YouTube Music").arg(R->Rows));
            } else {
                emit importFinished(false, QStringLiteral("Couldn't import: %1").arg(Q(R.error().Message)));
                refreshImport();
            }
        });
    });
}

HistoryModel::HistoryModel(LoaderFn InLoader, DeleterFn InDeleter, QObject* Parent)
    : VariantListModel(HistoryRoleKeys(), Parent), Loader(std::move(InLoader)), Deleter(std::move(InDeleter)) {
    ReloadSoon.setSingleShot(true);
    ReloadSoon.setInterval(1500);
    connect(&ReloadSoon, &QTimer::timeout, this, [this] { reload(); });
    reload();
}

void HistoryModel::Subscribe(EventBus& Bus) {
    Subscriptions.push_back(Bus.Subscribe<Events::PlaybackInstance>([this, Self = QPointer<QObject>(this)](const Events::PlaybackInstance& E) {
        if (E.Event.Type == PlaybackInstanceEvent::Kind::Ended) {
            PostToGui(Self, [this] { ReloadSoon.start(); });
        }
    }));
}

void HistoryModel::reload() {
    if (!Loader) {
        return;
    }
    const int ThisLoad = ++Generation;
    bLoading = true;
    Error.clear();
    emit loadingChanged();
    Loader(1000, [this, Self = QPointer<QObject>(this), ThisLoad](Result<std::vector<PlayRecord>> R) {
        PostToGui(Self, [this, ThisLoad, R = std::move(R)] {
            if (ThisLoad != Generation) {
                return;
            }
            bLoading = false;
            if (R) {
                Show(*R);
            } else {
                Error = Q(R.error().Message);
            }
            emit loadingChanged();
        });
    });
}

void HistoryModel::Show(const std::vector<PlayRecord>& Plays) {
    // Artwork from the library where we have it (the play log stores none).
    std::unordered_map<std::string, std::string> Thumbs;
    if (EngineRef) {
        for (const Playlist& P : EngineRef->GetLibrary()->Playlists) {
            for (const Track& T : P.Tracks) {
                if (!T.ThumbnailUrl.empty()) {
                    Thumbs.try_emplace(T.VideoId, T.ThumbnailUrl);
                }
            }
        }
    }
    const std::int64_t Now = NowOverride != 0 ? NowOverride : QDateTime::currentSecsSinceEpoch();
    const int NowOffset = NowOverride != 0 ? NowOffsetMinutes : QDateTime::currentDateTime().offsetFromUtc() / 60;
    const std::int64_t Today = FloorDiv(Now + std::int64_t{NowOffset} * 60, 86400);
    const QLocale Locale;

    QList<QVariantMap> NewRows;
    NewRows.reserve(static_cast<qsizetype>(Plays.size()));
    for (const PlayRecord& P : Plays) {
        Track T;
        T.VideoId = P.VideoId;
        T.Title = P.Title;
        T.Artists = P.Artists;
        T.Album = {P.AlbumId, P.AlbumName};
        T.DurationSeconds = static_cast<int>(P.DurationMs / 1000);
        if (T.DurationSeconds > 0) {
            T.DurationLabel = S(QStringLiteral("%1:%2").arg(T.DurationSeconds / 60).arg(T.DurationSeconds % 60, 2, 10, QLatin1Char('0')));
        }
        T.bExplicit = P.bExplicit;
        if (const auto It = Thumbs.find(P.VideoId); It != Thumbs.end()) {
            T.ThumbnailUrl = It->second;
        } else if (IsVideoId(P.VideoId)) {
            T.ThumbnailUrl = "https://i.ytimg.com/vi/" + P.VideoId + "/hqdefault.jpg";
        }
        QVariantMap Row = Convert::ToVariant(T);
        if (P.Title.empty()) {
            Row.insert("title", QStringLiteral("Unknown track")); // a play whose track row isn't written yet (still playing)
        }
        Row.insert("playable", !EngineRef || EngineRef->Playback().IsPlayable(P.VideoId));

        const std::int64_t LocalSeconds = P.StartedAtUtc + std::int64_t{P.UtcOffsetMinutes} * 60;
        const std::int64_t Day = FloorDiv(LocalSeconds, 86400);
        const QDateTime Local = QDateTime::fromSecsSinceEpoch(LocalSeconds, QTimeZone::UTC); // already shifted to the play's local time
        QString DayLabel;
        const std::int64_t Ago = Today - Day;
        if (Ago == 0) {
            DayLabel = QStringLiteral("Today");
        } else if (Ago == 1) {
            DayLabel = QStringLiteral("Yesterday");
        } else if (Ago > 1 && Ago < 7) {
            DayLabel = Locale.dayName(Local.date().dayOfWeek());
        } else {
            const bool bThisYear = Local.date().year() == QDateTime::fromSecsSinceEpoch(Now + std::int64_t{NowOffset} * 60, QTimeZone::UTC).date().year();
            DayLabel = Locale.toString(Local.date(), bThisYear ? QStringLiteral("d MMMM") : QStringLiteral("d MMMM yyyy"));
        }
        Row.insert("instanceId", Q(P.InstanceId));
        Row.insert("startedAt", static_cast<qint64>(P.StartedAtUtc));
        Row.insert("dayKey", static_cast<qint64>(Day));
        Row.insert("dayLabel", DayLabel);
        Row.insert("timeLabel", Locale.toString(Local.time(), QLocale::ShortFormat));
        Row.insert("completed", P.bCompleted);
        Row.insert("skipped", P.bSkipped);
        Row.insert("source", Q(P.SourceContext));
        NewRows.push_back(std::move(Row));
    }
    SetRows(std::move(NewRows));
}

void HistoryModel::remove(const int Index) {
    if (Index < 0 || Index >= Rows.size() || !Deleter) {
        return;
    }
    const QString Id = Rows[Index].value("instanceId").toString();
    // Optimistic: the row goes now; a failure reloads the truth.
    QList<QVariantMap> NewRows = Rows;
    NewRows.removeAt(Index);
    SetRows(std::move(NewRows));
    Deleter(Id, [this, Self = QPointer<QObject>(this)](Result<void> R) {
        PostToGui(Self, [this, bOk = R.has_value(), Message = R ? std::string() : R.error().Message] {
            emit deleted(bOk, bOk ? QStringLiteral("Removed from history") : QStringLiteral("Couldn't remove it: %1").arg(Q(Message)));
            if (!bOk) {
                reload();
            }
        });
    });
}

void HistoryModel::clearAll() {
    if (!Deleter) {
        return;
    }
    ++Generation; // drop any load in flight: it would bring the deleted rows back
    SetRows({});
    Deleter({}, [this, Self = QPointer<QObject>(this)](Result<void> R) {
        PostToGui(Self, [this, bOk = R.has_value(), Message = R ? std::string() : R.error().Message] {
            emit deleted(bOk, bOk ? QStringLiteral("Listening history cleared") : QStringLiteral("Couldn't clear history: %1").arg(Q(Message)));
            reload();
        });
    });
}

void HistoryModel::playAt(const int Index) {
    Engine* E = AppContext::GetEngine();
    if (!E || Index < 0 || Index >= Rows.size()) {
        return;
    }
    std::vector<Track> List;
    for (qsizetype I = Index; I < Rows.size(); ++I) {
        List.push_back(Convert::TrackFromVariant(Rows[I]));
    }
    QueueContext Context;
    Context.Title = "History";
    E->PlayTracks(List, 0, std::move(Context));
}

} // namespace unsignedhx
