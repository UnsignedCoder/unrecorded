#include "app/Public/Bridge/ActionBridge.h"

#include <algorithm>

#include <QClipboard>
#include <QGuiApplication>
#include <QQmlEngine>
#include <QSet>

#include "app/Public/Bridge/BridgeSupport.h"
#include "engine/Public/Library/LibraryCache.h"

namespace unsignedhx {

namespace {
    bool MatchesIdChars(const QString& Id, const qsizetype MinLength, const qsizetype MaxLength) {
        if (Id.size() < MinLength || Id.size() > MaxLength) {
            return false;
        }
        for (const QChar C : Id) {
            const char16_t U = C.unicode();
            const bool bOk = (U >= 'A' && U <= 'Z') || (U >= 'a' && U <= 'z') || (U >= '0' && U <= '9') || U == '_' || U == '-';
            if (!bOk) {
                return false;
            }
        }
        return true;
    }

    QStringList ValidVideoIds(const QStringList& Ids) {
        QStringList Out;
        for (const QString& Id : Ids) {
            if (ActionBridge::IsValidVideoId(Id) && !Out.contains(Id)) {
                Out.push_back(Id);
            }
        }
        return Out;
    }

    std::vector<PlaylistEdit> AddEdits(const QStringList& VideoIds) {
        std::vector<PlaylistEdit> Edits;
        for (const QString& Id : VideoIds) {
            Edits.push_back(PlaylistEdit{.Action = PlaylistEdit::Kind::AddVideo, .VideoId = S(Id)});
        }
        return Edits;
    }

    /** The state names QML sees; empty = no download. */
    QString StateName(const DownloadState State) {
        switch (State) {
        case DownloadState::Queued: return QStringLiteral("queued");
        case DownloadState::Downloading: return QStringLiteral("downloading");
        case DownloadState::Downloaded: return QStringLiteral("downloaded");
        case DownloadState::Failed: return QStringLiteral("failed");
        case DownloadState::None: break;
        }
        return {};
    }
} // namespace

ActionBridge::ActionBridge(Engine* InEngine, QObject* Parent) : QObject(Parent), EngineRef(InEngine) {
    if (!EngineRef) {
        return;
    }
    RefreshPlaylists();
    refreshDownloads();
    DownloadsTimer.setSingleShot(true);
    DownloadsTimer.setInterval(150); // queueing a playlist or cancelling it changes many at once
    connect(&DownloadsTimer, &QTimer::timeout, this, [this] { refreshDownloads(); });
    Subscriptions.push_back(EngineRef->Events().Subscribe<Events::DownloadItemChanged>([this, Self = QPointer<QObject>(this)](const Events::DownloadItemChanged& E) {
        PostToGui(Self, [this, Item = E.Item] { OnDownloadItem(Item); });
    }));
    Subscriptions.push_back(EngineRef->Events().Subscribe<Events::DownloadProgressChanged>([this, Self = QPointer<QObject>(this)](const Events::DownloadProgressChanged&) {
        PostToGui(Self, [this] { DownloadsTimer.start(); }); // the batch counters, or the wait for Wi-Fi
    }));
    Subscriptions.push_back(EngineRef->Events().Subscribe<Events::LibraryUpdated>([this, Self = QPointer<QObject>(this)](const Events::LibraryUpdated&) {
        PostToGui(Self, [this] {
            RefreshPlaylists();
            refreshDownloads(); // titles come from the library too
        });
    }));
}

ActionBridge::~ActionBridge() = default;

ActionBridge* ActionBridge::create(QQmlEngine*, QJSEngine*) {
    auto* Bridge = new ActionBridge(AppContext::GetEngine());
    QQmlEngine::setObjectOwnership(Bridge, QQmlEngine::JavaScriptOwnership);
    return Bridge;
}

bool ActionBridge::IsValidVideoId(const QString& Id) {
    return MatchesIdChars(Id, 11, 11);
}

bool ActionBridge::IsValidPlaylistId(const QString& Id) {
    return MatchesIdChars(Id, 2, 128);
}

bool ActionBridge::IsValidBrowseId(const QString& Id) {
    return MatchesIdChars(Id, 2, 128);
}

QString ActionBridge::ShareUrlFor(const QString& Kind, const QString& Id) {
    static const QString Base = QStringLiteral("https://music.youtube.com/");
    if (Kind == QLatin1String("song") || Kind == QLatin1String("video") || Kind == QLatin1String("track")) {
        return IsValidVideoId(Id) ? Base + QStringLiteral("watch?v=") + Id : QString();
    }
    if (Kind == QLatin1String("playlist")) {
        const QString Bare = Id.startsWith(QLatin1String("VL")) ? Id.mid(2) : Id;
        return IsValidPlaylistId(Bare) ? Base + QStringLiteral("playlist?list=") + Bare : QString();
    }
    if (Kind == QLatin1String("album") || Kind == QLatin1String("single")) {
        return IsValidBrowseId(Id) && Id.startsWith(QLatin1String("MPRE")) ? Base + QStringLiteral("browse/") + Id : QString();
    }
    if (Kind == QLatin1String("artist")) {
        return IsValidBrowseId(Id) && Id.startsWith(QLatin1String("UC")) ? Base + QStringLiteral("channel/") + Id : QString();
    }
    return {};
}

void ActionBridge::ToastError(const QString& What, const int Code, const QString& Message) {
    if (Code == static_cast<int>(ErrorCode::NotSignedIn) || Code == static_cast<int>(ErrorCode::AuthExpired)) {
        emit toast(tr("Sign in to %1").arg(What));
        return;
    }
    emit toast(tr("Couldn't %1: %2").arg(What, Message));
}

void ActionBridge::queueTracks(const QVariantList& Tracks, const bool bNext) {
    std::vector<Track> List;
    for (const QVariant& T : Tracks) {
        const QVariantMap Map = T.toMap();
        if (IsValidVideoId(Map.value(QStringLiteral("videoId")).toString())) {
            List.push_back(Convert::TrackFromVariant(Map));
        }
    }
    if (List.empty()) {
        emit toast(tr("Nothing to add to the queue"));
        return;
    }
    if (!EngineRef) {
        return;
    }
    if (bNext) {
        EngineRef->Queue().PlayNext(List);
    } else {
        EngineRef->Queue().AddToQueue(List);
    }
    const QString Name = List.size() == 1 ? Q(List.front().Title) : tr("%n songs", nullptr, static_cast<int>(List.size()));
    emit toast(bNext ? tr("%1 plays next").arg(Name) : tr("Added %1 to the queue").arg(Name));
}

void ActionBridge::queueCollection(const QString& Kind, const QString& Id, const bool bNext) {
    if (!EngineRef) {
        return;
    }
    auto Finish = [this, Self = QPointer<QObject>(this), bNext](Result<std::vector<Track>> R) {
        if (!R) {
            PostToGui(Self, [this, Code = static_cast<int>(R.error().Code), M = Q(R.error().Message)] { ToastError(tr("load those songs"), Code, M); });
            return;
        }
        PostToGui(Self, [this, bNext, List = Convert::ToVariant(*R)] { queueTracks(List, bNext); });
    };
    if (Kind == QLatin1String("album") || Kind == QLatin1String("single")) {
        if (!IsValidBrowseId(Id)) {
            return;
        }
        EngineRef->GetAlbum(S(Id), [Finish](Result<Album> R) {
            Finish(R ? Result<std::vector<Track>>(std::move(R->Tracks)) : std::unexpected(R.error()));
        });
        return;
    }
    if (Kind == QLatin1String("playlist")) {
        const QString Bare = Id.startsWith(QLatin1String("VL")) ? Id.mid(2) : Id;
        if (!IsValidPlaylistId(Bare)) {
            return;
        }
        EngineRef->GetPlaylist(S(Bare), [Finish](Result<Playlist> R) {
            Finish(R ? Result<std::vector<Track>>(std::move(R->Tracks)) : std::unexpected(R.error()));
        });
    }
}

void ActionBridge::addToPlaylist(const QString& PlaylistId, const QString& PlaylistTitle, const QStringList& VideoIds) {
    const QStringList Ids = ValidVideoIds(VideoIds);
    if (!IsValidPlaylistId(PlaylistId) || Ids.isEmpty() || !EngineRef) {
        return;
    }
    // Optimistic (ADR-0039): confirm at once; only a failure speaks up later.
    emit toast(tr("Added to %1").arg(PlaylistTitle));
    EngineRef->EditPlaylist(S(PlaylistId), AddEdits(Ids), [this, Self = QPointer<QObject>(this)](Result<void> R) {
        if (R) {
            return;
        }
        PostToGui(Self, [this, Code = static_cast<int>(R.error().Code), M = Q(R.error().Message)] { ToastError(tr("add to the playlist"), Code, M); });
    });
}

QStringList ActionBridge::playlistDuplicates(const QString& PlaylistId, const QStringList& VideoIds) const {
    QStringList Out;
    if (!EngineRef || !IsValidPlaylistId(PlaylistId)) {
        return Out;
    }
    const std::shared_ptr<const LibrarySnapshot> Library = EngineRef->GetLibrary();
    return Library ? FindDuplicates(*Library, PlaylistId, VideoIds) : Out;
}

QStringList ActionBridge::FindDuplicates(const LibrarySnapshot& Library, const QString& PlaylistId, const QStringList& VideoIds) {
    QStringList Out;
    if (!IsValidPlaylistId(PlaylistId)) {
        return Out;
    }
    const std::string Wanted = S(PlaylistId);
    const auto Found = std::ranges::find_if(Library.Playlists, [&Wanted](const Playlist& P) { return P.Id == Wanted; });
    if (Found == Library.Playlists.end()) {
        return Out;
    }
    QSet<QString> Present;
    for (const Track& T : Found->Tracks) {
        Present.insert(Q(T.VideoId));
    }
    for (const QString& Id : ValidVideoIds(VideoIds)) {
        if (Present.contains(Id) && !Out.contains(Id)) {
            Out.push_back(Id);
        }
    }
    return Out;
}

void ActionBridge::createPlaylistWith(const QString& Title, const QStringList& VideoIds) {
    const QString Name = Title.trimmed().left(150);
    const QStringList Ids = ValidVideoIds(VideoIds);
    if (Name.isEmpty() || !EngineRef) {
        return;
    }
    EngineRef->CreatePlaylist(S(Name), {}, "PRIVATE", [this, Self = QPointer<QObject>(this), Name, Ids](Result<std::string> R) {
        if (!R) {
            PostToGui(Self, [this, Code = static_cast<int>(R.error().Code), M = Q(R.error().Message)] { ToastError(tr("create the playlist"), Code, M); });
            return;
        }
        PostToGui(Self, [this, Name, Ids, NewId = Q(*R)] {
            if (Ids.isEmpty()) {
                emit toast(tr("Created %1").arg(Name));
                return;
            }
            addToPlaylist(NewId, Name, Ids);
        });
    });
}

void ActionBridge::setDownloaded(const QVariantMap& Track, const bool bDownloaded) {
    const QString Id = Track.value(QStringLiteral("videoId")).toString();
    if (!IsValidVideoId(Id) || !EngineRef) {
        return;
    }
    const QString Title = Track.value(QStringLiteral("title")).toString();
    if (bDownloaded) {
        Announce.insert(Id, Title);
        EngineRef->QueueDownloads({DownloadTrack{.VideoId = S(Id),
                                                 .Title = S(Title),
                                                 .Artists = S(Track.value(QStringLiteral("artistsText")).toString()),
                                                 .Thumbnail = S(Track.value(QStringLiteral("thumbnail")).toString())}});
        const bool bWaits = EngineRef->GetDownloadSummary().Batch.bWaitingForNetwork;
        emit toast(bWaits ? tr("%1 will download once you're on an allowed network").arg(Title) : tr("Downloading %1…").arg(Title));
        return;
    }
    Announce.remove(Id);
    const bool bFinished = EngineRef->IsDownloaded(S(Id));
    EngineRef->SetDownloaded(S(Id), false, [this, Self = QPointer<QObject>(this), Title, bFinished](Result<void> R) {
        PostToGui(Self, [this, Title, bFinished, bOk = R.has_value(), Code = R ? 0 : static_cast<int>(R.error().Code), M = R ? QString() : Q(R.error().Message)] {
            refreshDownloads();
            if (!bOk) {
                ToastError(tr("remove the download"), Code, M);
                return;
            }
            emit toast(bFinished ? tr("Removed the download of %1").arg(Title) : tr("Cancelled the download of %1").arg(Title));
        });
    });
}

QVariantMap ActionBridge::downloadStatus(const QString& VideoId) const {
    if (!EngineRef || VideoId.isEmpty()) {
        return {};
    }
    const DownloadItem Item = EngineRef->GetDownloadItem(S(VideoId));
    if (Item.State == DownloadState::None) {
        return {};
    }
    const double Progress = Item.TotalBytes > 0 ? static_cast<double>(Item.DoneBytes) / static_cast<double>(Item.TotalBytes) : 0.0;
    return {{QStringLiteral("state"), StateName(Item.State)}, {QStringLiteral("progress"), std::clamp(Progress, 0.0, 1.0)}, {QStringLiteral("error"), Q(Item.Error)}};
}

void ActionBridge::retryDownloads() {
    if (EngineRef) {
        EngineRef->RetryDownloads();
    }
}

void ActionBridge::cancelDownloads() {
    Announce.clear();
    if (EngineRef) {
        EngineRef->CancelDownloads();
        emit toast(tr("Downloads cancelled"));
    }
}

void ActionBridge::removeAllDownloads() {
    Announce.clear();
    if (!EngineRef) {
        return;
    }
    EngineRef->RemoveAllDownloads([this, Self = QPointer<QObject>(this)](Result<void> R) {
        PostToGui(Self, [this, bOk = R.has_value(), Code = R ? 0 : static_cast<int>(R.error().Code), M = R ? QString() : Q(R.error().Message)] {
            refreshDownloads();
            if (!bOk) {
                ToastError(tr("remove the downloads"), Code, M);
                return;
            }
            emit toast(tr("All downloads removed"));
        });
    });
}

void ActionBridge::OnDownloadItem(const std::optional<DownloadItem>& Item) {
    ++DownloadActivity;
    emit downloadActivityChanged();
    if (!Item) {
        LastItem.clear();
        DownloadsTimer.start();
        return;
    }
    const QString Key = StateName(Item->State) + QLatin1Char(' ') + Q(Item->Track.VideoId);
    if (Item->State == DownloadState::Downloading && Key == LastItem) {
        return; // bytes only: the rings read them, the lists stay
    }
    LastItem = Key;
    DownloadsTimer.start();
    if (Item->State == DownloadState::Downloaded || Item->State == DownloadState::Failed) {
        if (const auto It = Announce.constFind(Q(Item->Track.VideoId)); It != Announce.constEnd()) {
            const QString Title = *It;
            Announce.erase(It);
            emit toast(Item->State == DownloadState::Downloaded ? tr("Downloaded %1").arg(Title)
                                                                : tr("Couldn't download %1: %2").arg(Title, Q(Item->Error)));
        }
    }
}

void ActionBridge::RefreshDownloadQueue() {
    QVariantList Rows;
    for (const DownloadItem& Item : EngineRef->GetDownloadItems()) {
        const QString Id = Q(Item.Track.VideoId);
        Rows.push_back(QVariantMap{
            {QStringLiteral("videoId"), Id},
            {QStringLiteral("title"), Item.Track.Title.empty() ? Id : Q(Item.Track.Title)},
            {QStringLiteral("artistsText"), Q(Item.Track.Artists)},
            {QStringLiteral("thumbnail"), Q(Item.Track.Thumbnail)},
            {QStringLiteral("state"), StateName(Item.State)},
            {QStringLiteral("error"), Q(Item.Error)},
        });
    }
    const DownloadSummary Summary = EngineRef->GetDownloadSummary();
    const QVariantMap Map{
        {QStringLiteral("pending"), Summary.Pending},
        {QStringLiteral("failed"), Summary.Failed},
        {QStringLiteral("done"), Summary.Batch.Done},
        {QStringLiteral("total"), Summary.Batch.Total},
        {QStringLiteral("waitingForNetwork"), Summary.Batch.bWaitingForNetwork},
    };
    if (Rows != DownloadQueue || Map != DownloadSummaryMap) {
        DownloadQueue = std::move(Rows);
        DownloadSummaryMap = Map;
        emit downloadQueueChanged();
    }
}

void ActionBridge::refreshDownloads() {
    if (!EngineRef) {
        return;
    }
    const AudioCacheInfo Info = EngineRef->GetAudioCacheInfo();
    // v24: the sealed inventory keeps each download's title. Older downloads and plain `DownloadTracks`
    // ids have none: the library snapshot may know them.
    QHash<QString, QVariantMap> Titles;
    const std::shared_ptr<const LibrarySnapshot> Library = EngineRef->GetLibrary();
    if (Library && std::ranges::any_of(Info.Downloads, [](const CacheEntry& E) { return E.Title.empty(); })) {
        for (const Playlist& P : Library->Playlists) {
            for (const Track& T : P.Tracks) {
                const QString Id = Q(T.VideoId);
                if (!Titles.contains(Id)) {
                    Titles.insert(Id, Convert::ToVariant(T));
                }
            }
        }
    }
    QVariantList Rows;
    QSet<QString> Ids;
    for (const CacheEntry& E : Info.Downloads) {
        const QString Id = Q(E.VideoId);
        const QVariantMap Known = Titles.value(Id);
        Ids.insert(Id);
        Rows.push_back(QVariantMap{
            {QStringLiteral("videoId"), Id},
            {QStringLiteral("bytes"), static_cast<qulonglong>(E.Bytes)},
            {QStringLiteral("title"), E.Title.empty() ? Known.value(QStringLiteral("title"), Id) : QVariant(Q(E.Title))},
            {QStringLiteral("artistsText"), E.Title.empty() ? Known.value(QStringLiteral("artistsText")) : QVariant(Q(E.Artists))},
            {QStringLiteral("thumbnail"), E.Title.empty() ? Known.value(QStringLiteral("thumbnail")) : QVariant(Q(E.Thumbnail))},
        });
    }
    Downloads = Rows;
    DownloadedIds = Ids;
    ++DownloadsRevision;
    emit downloadsChanged();
    ++DownloadActivity; // pins and removals change the rings too
    emit downloadActivityChanged();
    RefreshDownloadQueue();
}

bool ActionBridge::copyShareLink(const QString& Kind, const QString& Id) {
    const QString Url = ShareUrlFor(Kind, Id);
    if (Url.isEmpty()) {
        emit toast(tr("There's no link to share for this"));
        return false;
    }
    // No clipboard without a GUI application (QtTest's guiless runner).
    if (qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        QGuiApplication::clipboard()->setText(Url);
    }
    emit toast(tr("Link copied"));
    return true;
}

void ActionBridge::RefreshPlaylists() {
    QVariantList Out;
    if (EngineRef) {
        if (const std::shared_ptr<const LibrarySnapshot> Library = EngineRef->GetLibrary()) {
            for (const Playlist& P : Library->Playlists) {
                if (!P.bOwned || P.Id == "LM" || !IsValidPlaylistId(Q(P.Id))) {
                    continue;
                }
                Out.push_back(QVariantMap{
                    {QStringLiteral("playlistId"), Q(P.Id)},
                    {QStringLiteral("title"), Q(P.Title)},
                    {QStringLiteral("subtitle"), tr("%n songs", nullptr, P.TrackCount)},
                    {QStringLiteral("thumbnail"), Q(P.ThumbnailUrl)},
                });
            }
        }
    }
    EditablePlaylists = Out;
    emit playlistsChanged();
}

void ActionBridge::SetPlaylistsForTests(QVariantList Playlists) {
    EditablePlaylists = std::move(Playlists);
    emit playlistsChanged();
}

} // namespace unsignedhx
