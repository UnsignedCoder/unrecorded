#include "app/Public/Models/CollectionPageModel.h"

#include <algorithm>
#include <random>

#include "app/Public/Bridge/BridgeSupport.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/ListDiff.h"
#include "engine/Public/Library/LibraryCache.h"

namespace unsignedhx {

namespace {
    /** Row roles, in the order of CollectionRoleKeys(). */
    enum RoleKey : int {
        VideoId, Title, Artists, ArtistsTextKey, AlbumId, AlbumName, Duration, DurationLabel, Explicit, Thumbnail, SetVideoId, Like, Available, Playable,
        SourceIndex, Downloaded
    };

    QStringList CollectionRoleKeys() {
        QStringList Keys = {"videoId",  "title",     "artists",    "artistsText", "albumId",   "albumName", "duration",    "durationLabel",
                            "explicit", "thumbnail", "setVideoId", "like",        "available", "playable",  "sourceIndex", "downloaded"};
        return Keys;
    }

    const std::vector<Track>& NoTracks() {
        static const std::vector<Track> Empty;
        return Empty;
    }

    /** What the downloads list shows for a track, also offline. */
    DownloadTrack ToDownloadTrack(const Track& T) {
        return {.VideoId = T.VideoId, .Title = T.Title, .Artists = S(Convert::ArtistsText(T.Artists)), .Thumbnail = T.ThumbnailUrl};
    }

    bool Matches(const QString& Haystack, const QStringList& Tokens) {
        return std::ranges::all_of(Tokens, [&](const QString& Token) { return Haystack.contains(Token); });
    }
} // namespace

CollectionPageModel::CollectionPageModel(QObject* Parent) : VariantListModel(CollectionRoleKeys(), Parent) {
    DownloadsTimer.setSingleShot(true);
    DownloadsTimer.setInterval(200); // a big download sends an event per track: recount at most 5 times a second
    connect(&DownloadsTimer, &QTimer::timeout, this, [this] { RefreshDownloads(); });
    SignedIn = [] {
        Engine* Now = AppContext::GetEngine();
        return Now && Now->IsSignedIn();
    };
    Store = &CollectionStore::Instance();
    ConnectStore(Store);
    Engine* E = AppContext::GetEngine();
    if (!E) {
        return;
    }
    LocalSearch = [this](const QString& Query, const QString& PlaylistId) -> std::optional<std::vector<LibraryHit>> {
        Engine* Now = AppContext::GetEngine();
        const std::shared_ptr<const LibrarySnapshot> Library = Now ? Now->GetLibrary() : nullptr;
        const Playlist* Synced = Library ? Library->FindPlaylist(S(PlaylistId)) : nullptr;
        // The library index only knows the synced copy: if the page holds more (a copy that
        // stopped short, or tracks added since the sync), the page filter sees everything.
        if (!Synced || Synced->Tracks.size() < AllTracks().size()) {
            return std::nullopt;
        }
        return Now->SearchLibrary(S(Query), S(PlaylistId), 25'000);
    };
    Mutator = [](const QString& PlaylistId, std::vector<PlaylistEdit> Edits, std::function<void(Result<void>)> Done) {
        Engine* Now = AppContext::GetEngine();
        if (!Now) {
            Done(MakeError(ErrorCode::InvalidState, "no engine"));
            return;
        }
        Now->EditPlaylist(S(PlaylistId), Edits, std::move(Done));
    };
    Downloads.Download = [](const std::vector<DownloadTrack>& Tracks) {
        if (Engine* Now = AppContext::GetEngine()) { Now->QueueDownloads(Tracks); }
    };
    Downloads.Remove = [](const std::vector<std::string>& Ids, std::function<void(Result<void>)> Done) {
        Engine* Now = AppContext::GetEngine();
        if (!Now) {
            Done(MakeError(ErrorCode::InvalidState, "no engine"));
            return;
        }
        Now->RemoveDownloads(Ids, std::move(Done));
    };
    Downloads.IsDownloaded = [](const std::string& Id) {
        Engine* Now = AppContext::GetEngine();
        return Now && Now->IsDownloaded(Id);
    };
    Downloads.IsPending = [](const std::string& Id) {
        Engine* Now = AppContext::GetEngine();
        return Now && Now->IsDownloadPending(Id);
    };
    Subscriptions.push_back(E->Events().Subscribe<Events::DownloadProgressChanged>([this, Self = QPointer<QObject>(this)](const Events::DownloadProgressChanged& Ev) {
        PostToGui(Self, [this, P = Ev.Progress] {
            DownloadsTimer.start();
            if (P.bFinished && P.Failed > 0) {
                emit toast(tr("%1 of %2 downloads failed: %3").arg(P.Failed).arg(P.Total).arg(Q(P.Error)));
            }
        });
    }));
    // A sync can change the library copy the filter searches.
    Subscriptions.push_back(E->Events().Subscribe<Events::LibraryUpdated>([this, Self = QPointer<QObject>(this)](const Events::LibraryUpdated&) {
        PostToGui(Self, [this] {
            if (!Filter.isEmpty()) {
                Rebuild(true);
            }
        });
    }));
}

CollectionPageModel::~CollectionPageModel() {
    Detach();
}

// --- Store plumbing ---

void CollectionPageModel::ConnectStore(CollectionStore* InStore) {
    if (!InStore || std::ranges::find(Connected, InStore) != Connected.end()) {
        return;
    }
    Connected.push_back(InStore);
    // Only the store this page uses right now is listened to (the key alone isn't enough: a
    // private test store and the shared one can both hold "playlist:PL1").
    connect(InStore, &CollectionStore::reset, this, [this, InStore](const QString& K) { if (InStore == Store) { OnReset(K); } });
    connect(InStore, &CollectionStore::appended, this, [this, InStore](const QString& K, int From, int Count) { if (InStore == Store) { OnAppended(K, From, Count); } });
    connect(InStore, &CollectionStore::stateChanged, this, [this, InStore](const QString& K) { if (InStore == Store) { OnState(K); } });
}

CollectionStore& CollectionPageModel::OwnStore() {
    if (!PrivateStore) {
        PrivateStore = std::make_unique<CollectionStore>();
        PrivateStore->SetRefreshIntervalMs(0);
    }
    return *PrivateStore;
}

void CollectionPageModel::SetStore(CollectionStore* InStore) {
    if (!InStore || InStore == Store) {
        return;
    }
    Detach();
    Store = InStore;
    ConnectStore(Store);
    Attach();
}

void CollectionPageModel::SetLoader(LoaderFn InLoader) {
    OwnStore().SetLoader(std::move(InLoader));
    SetStore(PrivateStore.get());
}

void CollectionPageModel::SetContinuation(CollectionStore::ContinuationFn InContinuation) {
    OwnStore().SetContinuation(std::move(InContinuation));
}

CollectionStore::Entry* CollectionPageModel::Current() const {
    return Store && !Key.isEmpty() ? Store->Find(Key) : nullptr;
}

const std::vector<Track>& CollectionPageModel::AllTracks() const {
    const CollectionStore::Entry* E = Current();
    return E ? E->Tracks : NoTracks();
}

void CollectionPageModel::Detach() {
    if (Store && !Key.isEmpty()) {
        Store->Release(Key);
    }
    Key.clear();
    bDownloadFollow = false;
}

void CollectionPageModel::Attach() {
    Detach();
    if (Store && !Kind.isEmpty() && (!SourceId.isEmpty() || Kind == QStringLiteral("liked"))) {
        Key = Store->Open(Kind, SourceId);
        Store->Retain(Key);
    }
    Rebuild();
    RefreshDownloads();
    emit headerChanged();
    emit loadingChanged();
}

void CollectionPageModel::SetKind(const QString& Value) {
    if (Kind == Value) {
        return;
    }
    Kind = Value;
    emit sourceChanged();
    Attach();
}

void CollectionPageModel::SetSourceId(const QString& Value) {
    if (SourceId == Value) {
        return;
    }
    SourceId = Value;
    emit sourceChanged();
    Attach();
}

void CollectionPageModel::reload() {
    if (Store && !Key.isEmpty()) {
        Store->Reload(Key);
    } else {
        Attach();
    }
}

void CollectionPageModel::retryLoadAll() {
    if (Store && !Key.isEmpty()) {
        Store->Resume(Key);
    }
}

void CollectionPageModel::Show(QVariantMap InHeader, std::vector<Track> InTracks) {
    CollectionStore& Own = OwnStore();
    Detach();
    Store = &Own;
    ConnectStore(Store);
    const QString ShownKind = Kind.isEmpty() ? InHeader.value("kind", QStringLiteral("playlist")).toString() : Kind;
    Key = Own.Put(ShownKind, SourceId.isEmpty() ? QStringLiteral("shown") : SourceId, std::move(InHeader), std::move(InTracks));
    Own.Retain(Key);
    Rebuild();
    RefreshDownloads();
    emit headerChanged();
    emit loadingChanged();
}

void CollectionPageModel::OnReset(const QString& InKey) {
    if (InKey != Key) {
        return;
    }
    Rebuild(true); // a refresh, an edit or a library change: animate the difference
    RefreshDownloads();
}

void CollectionPageModel::OnAppended(const QString& InKey, const int From, const int Count) {
    const CollectionStore::Entry* E = Current();
    if (InKey != Key || !E || Count <= 0) {
        return;
    }
    const std::vector<Track>& All = E->Tracks;
    const int End = std::min<int>(From + Count, static_cast<int>(All.size()));
    // New rows: all of them, or the ones the active filter matches. One insert per batch.
    std::vector<int> Added;
    if (Filter.trimmed().isEmpty()) {
        for (int I = From; I < End; ++I) {
            Added.push_back(I);
        }
    } else if (FilterSource == QStringLiteral("library")) {
        Rebuild(true); // the library index already covers the whole synced copy
        return;
    } else {
        const QStringList Tokens = FilterTokens();
        for (int I = From; I < End; ++I) {
            const QString Text = static_cast<std::size_t>(I) < E->Folded.size() ? E->Folded[static_cast<std::size_t>(I)] : CollectionStore::Haystack(All[static_cast<std::size_t>(I)]);
            if (Matches(Text, Tokens)) {
                Added.push_back(I);
            }
        }
    }
    if (!Added.empty()) {
        const int First = static_cast<int>(Visible.size());
        beginInsertRows({}, First, First + static_cast<int>(Added.size()) - 1);
        Visible.insert(Visible.end(), Added.begin(), Added.end());
        for (const int At : Added) {
            VisibleKeys.push_back(TrackKey(All[static_cast<std::size_t>(At)]));
            VisibleSigs.push_back(RowSignature(All[static_cast<std::size_t>(At)], At));
        }
        endInsertRows();
        emit countChanged();
    }
    // Downloads: count the new tracks only, and queue them if a download of this list is running.
    std::vector<DownloadTrack> ToDownload;
    int NewlyPinned = 0;
    for (int I = From; I < End; ++I) {
        const Track& T = All[static_cast<std::size_t>(I)];
        const bool bPinned = Downloads.IsDownloaded && Downloads.IsDownloaded(T.VideoId);
        NewlyPinned += bPinned ? 1 : 0;
        if (bDownloadFollow && !bPinned && T.bIsAvailable && !T.VideoId.empty()) {
            ToDownload.push_back(ToDownloadTrack(T));
        }
    }
    if (!ToDownload.empty() && Downloads.Download) {
        Downloads.Download(ToDownload);
    }
    if (NewlyPinned > 0 || !ToDownload.empty()) {
        DownloadedCount += NewlyPinned;
        bDownloading = bDownloading || !ToDownload.empty();
        emit downloadsChanged();
    }
}

void CollectionPageModel::OnState(const QString& InKey) {
    if (InKey != Key) {
        return;
    }
    const CollectionStore::Entry* E = Current();
    if (E && E->bComplete) {
        bDownloadFollow = false;
    }
    emit headerChanged();
    emit loadingChanged();
}

// --- State ---

bool CollectionPageModel::IsLoading() const {
    const CollectionStore::Entry* E = Current();
    return E && E->bLoadingFirst;
}

QString CollectionPageModel::GetError() const {
    const CollectionStore::Entry* E = Current();
    return E ? E->Error : QString();
}

bool CollectionPageModel::IsLoadingAll() const {
    const CollectionStore::Entry* E = Current();
    return E && E->bFetching;
}

bool CollectionPageModel::IsComplete() const {
    const CollectionStore::Entry* E = Current();
    return E && E->bComplete;
}

QString CollectionPageModel::GetLoadAllError() const {
    const CollectionStore::Entry* E = Current();
    return E ? E->FetchError : QString();
}

int CollectionPageModel::GetExpectedCount() const {
    const CollectionStore::Entry* E = Current();
    return E ? std::max(E->Header.value("trackCount").toInt(), static_cast<int>(E->Tracks.size())) : 0;
}

QVariantMap CollectionPageModel::GetHeader() const {
    const CollectionStore::Entry* E = Current();
    return E ? E->Header : QVariantMap{};
}

int CollectionPageModel::GetTotalCount() const {
    return static_cast<int>(AllTracks().size());
}

bool CollectionPageModel::IsEditable() const {
    return GetHeader().value("owned").toBool() && (!SignedIn || SignedIn());
}

// --- Rows ---

int CollectionPageModel::rowCount(const QModelIndex& Parent) const {
    return Parent.isValid() ? 0 : static_cast<int>(Visible.size());
}

QVariant CollectionPageModel::data(const QModelIndex& Index, const int Role) const {
    const int RoleIndex = Role - Qt::UserRole - 1;
    const std::vector<Track>& All = AllTracks();
    if (!Index.isValid() || Index.row() < 0 || Index.row() >= static_cast<int>(Visible.size()) || RoleIndex < 0 || RoleIndex >= RoleKeys.size()) {
        return {};
    }
    const int At = Visible[static_cast<std::size_t>(Index.row())];
    if (At < 0 || At >= static_cast<int>(All.size())) {
        return {};
    }
    const Track& T = All[static_cast<std::size_t>(At)];
    switch (RoleIndex) {
    case VideoId: return Q(T.VideoId);
    case Title: return Q(T.Title);
    case Artists: return Convert::ToVariant(T.Artists);
    case ArtistsTextKey: return Convert::ArtistsText(T.Artists);
    case AlbumId: return Q(T.Album.Id);
    case AlbumName: return Q(T.Album.Name);
    case Duration: return T.DurationSeconds;
    case DurationLabel: return Q(T.DurationLabel);
    case Explicit: return T.bExplicit;
    case Thumbnail: return Q(T.ThumbnailUrl);
    case SetVideoId: return Q(T.SetVideoId);
    case Like: return QString::fromLatin1(T.Like == LikeStatus::Like ? "like" : T.Like == LikeStatus::Dislike ? "dislike" : "none");
    case Available: return T.bIsAvailable;
    case Playable: {
        Engine* E = AppContext::GetEngine();
        return T.bIsAvailable && (!E || E->Playback().IsPlayable(T.VideoId));
    }
    case SourceIndex: return At;
    case Downloaded: return Downloads.IsDownloaded && Downloads.IsDownloaded(T.VideoId);
    default: return {};
    }
}

QVariantMap CollectionPageModel::get(const int Row) const {
    const std::vector<Track>& All = AllTracks();
    if (Row < 0 || Row >= static_cast<int>(Visible.size())) {
        return {};
    }
    const int At = Visible[static_cast<std::size_t>(Row)];
    if (At < 0 || At >= static_cast<int>(All.size())) {
        return {};
    }
    QVariantMap Out = Convert::ToVariant(All[static_cast<std::size_t>(At)]);
    const QModelIndex Index = index(Row);
    Out.insert("playable", data(Index, Qt::UserRole + 1 + Playable));
    Out.insert("sourceIndex", At);
    Out.insert("downloaded", data(Index, Qt::UserRole + 1 + Downloaded));
    return Out;
}

QVariantList CollectionPageModel::rows() const {
    QVariantList Out;
    Out.reserve(static_cast<qsizetype>(Visible.size()));
    for (int I = 0; I < static_cast<int>(Visible.size()); ++I) {
        Out.push_back(get(I));
    }
    return Out;
}

// --- Filter ---

QStringList CollectionPageModel::FilterTokens() const {
    return Fold(Filter.trimmed()).split(QLatin1Char(' '), Qt::SkipEmptyParts);
}

std::vector<int> CollectionPageModel::FilterTracks(const std::vector<Track>& InTracks, const QString& Query) {
    const QStringList Tokens = Fold(Query).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    std::vector<int> Out;
    for (int I = 0; I < static_cast<int>(InTracks.size()); ++I) {
        if (Matches(CollectionStore::Haystack(InTracks[static_cast<std::size_t>(I)]), Tokens)) {
            Out.push_back(I);
        }
    }
    return Out;
}

QString CollectionPageModel::PlaylistIdForSearch() const {
    return Kind == QStringLiteral("liked") ? QStringLiteral("LM") : GetHeader().value("playlistId").toString();
}

void CollectionPageModel::SetFilter(const QString& Value) {
    if (Filter == Value) {
        return;
    }
    Filter = Value;
    Rebuild();
}

void CollectionPageModel::Rebuild(const bool bAnimate) {
    const CollectionStore::Entry* E = Current();
    const std::vector<Track>& All = AllTracks();
    std::vector<int> NewVisible;
    const QString Query = Filter.trimmed();
    QString Source;
    if (Query.isEmpty()) {
        NewVisible.resize(All.size());
        for (int I = 0; I < static_cast<int>(All.size()); ++I) {
            NewVisible[static_cast<std::size_t>(I)] = I;
        }
    } else {
        const QString PlaylistId = PlaylistIdForSearch();
        std::optional<std::vector<LibraryHit>> Hits;
        if (Kind != QStringLiteral("album") && LocalSearch && !PlaylistId.isEmpty()) {
            Hits = LocalSearch(Query, PlaylistId);
        }
        if (Hits) {
            // Map hits from the synced copy onto this page's list (positions can drift after edits).
            Source = QStringLiteral("library");
            std::vector<bool> Seen(All.size(), false);
            for (const LibraryHit& Hit : *Hits) {
                int At = -1;
                if (Hit.Position >= 0 && Hit.Position < static_cast<int>(All.size()) && All[static_cast<std::size_t>(Hit.Position)].VideoId == Hit.Song.VideoId) {
                    At = Hit.Position;
                } else {
                    const auto It = std::ranges::find_if(All, [&](const Track& T) { return T.VideoId == Hit.Song.VideoId; });
                    At = It == All.end() ? -1 : static_cast<int>(It - All.begin());
                }
                if (At >= 0 && !Seen[static_cast<std::size_t>(At)]) {
                    Seen[static_cast<std::size_t>(At)] = true;
                    NewVisible.push_back(At);
                }
            }
            std::ranges::sort(NewVisible); // playlist order
        } else {
            // Haystacks were folded on the engine worker when the batch arrived.
            Source = QStringLiteral("page");
            const QStringList Tokens = FilterTokens();
            for (int I = 0; I < static_cast<int>(All.size()); ++I) {
                const bool bFolded = E && static_cast<std::size_t>(I) < E->Folded.size();
                if (Matches(bFolded ? E->Folded[static_cast<std::size_t>(I)] : CollectionStore::Haystack(All[static_cast<std::size_t>(I)]), Tokens)) {
                    NewVisible.push_back(I);
                }
            }
        }
    }
    ApplyVisible(std::move(NewVisible), bAnimate);
    FilterSource = Source;
    emit filterChanged();
}

QString CollectionPageModel::TrackKey(const Track& T) {
    // The playlist entry id tells two copies of one song apart; albums and liked songs have none.
    return T.SetVideoId.empty() ? QStringLiteral("v:") + Q(T.VideoId) : QStringLiteral("s:") + Q(T.SetVideoId);
}

std::size_t CollectionPageModel::RowSignature(const Track& T, const int SourceIndex) {
    // What a row shows: if any of it changes, the row gets dataChanged after a diff.
    std::size_t H = qHash(Q(T.Title));
    for (const ArtistRef& A : T.Artists) {
        H = H * 31 + qHash(Q(A.Name)) + qHash(Q(A.Id));
    }
    H = H * 31 + qHash(Q(T.ThumbnailUrl));
    H = H * 31 + qHash(Q(T.Album.Name)) + qHash(Q(T.DurationLabel));
    H = H * 31 + static_cast<std::size_t>(T.Like) * 7 + (T.bIsAvailable ? 1 : 0) + (T.bExplicit ? 2 : 0) + static_cast<std::size_t>(T.DurationSeconds);
    return H * 31 + static_cast<std::size_t>(SourceIndex); // album numbering follows the position
}

void CollectionPageModel::ApplyVisible(std::vector<int> NewVisible, const bool bAnimate) {
    const std::vector<Track>& All = AllTracks();
    std::vector<QString> NewKeys;
    std::vector<std::size_t> NewSigs;
    NewKeys.reserve(NewVisible.size());
    NewSigs.reserve(NewVisible.size());
    for (const int At : NewVisible) {
        const Track& T = All[static_cast<std::size_t>(At)];
        NewKeys.push_back(TrackKey(T));
        NewSigs.push_back(RowSignature(T, At));
    }
    const auto Reset = [&] {
        beginResetModel();
        Visible = std::move(NewVisible);
        VisibleKeys = std::move(NewKeys);
        VisibleSigs = std::move(NewSigs);
        endResetModel();
        emit countChanged();
    };
    // A first fill, a new filter or a different list resets; a refresh, an edit or a library
    // change of the list on screen is a diff the view animates (ADR-0180).
    if (!bAnimate || Visible.empty() || VisibleKeys.size() != Visible.size()) {
        Reset();
        return;
    }
    const ListDiff::Plan Plan = ListDiff::Compute<QString>(std::span<const QString>(VisibleKeys), std::span<const QString>(NewKeys), 64);
    if (Plan.bTooMany) {
        Reset();
        return;
    }
    if (Plan.IsIdentity() && Visible == NewVisible && VisibleSigs == NewSigs) {
        return;
    }
    // The tracks behind the indices have already changed: point every kept row at its track's
    // new index first, so each intermediate state a view reads is right (removed rows read nothing).
    std::vector<int> NewRowOfOld(Visible.size(), -1);
    for (std::size_t J = 0; J < Plan.OldIndexOf.size(); ++J) {
        if (Plan.OldIndexOf[J] >= 0) {
            NewRowOfOld[static_cast<std::size_t>(Plan.OldIndexOf[J])] = static_cast<int>(J);
        }
    }
    for (std::size_t R = 0; R < Visible.size(); ++R) {
        Visible[R] = NewRowOfOld[R] >= 0 ? NewVisible[static_cast<std::size_t>(NewRowOfOld[R])] : -1;
    }
    const std::size_t OldCount = Visible.size();
    for (const ListDiff::Op& Step : Plan.Ops) {
        switch (Step.Type) {
            case ListDiff::Op::Kind::Remove:
                beginRemoveRows({}, Step.At, Step.At + Step.Count - 1);
                Visible.erase(Visible.begin() + Step.At, Visible.begin() + Step.At + Step.Count);
                VisibleKeys.erase(VisibleKeys.begin() + Step.At, VisibleKeys.begin() + Step.At + Step.Count);
                VisibleSigs.erase(VisibleSigs.begin() + Step.At, VisibleSigs.begin() + Step.At + Step.Count);
                endRemoveRows();
                break;
            case ListDiff::Op::Kind::Move: {
                beginMoveRows({}, Step.At, Step.At, {}, Step.To > Step.At ? Step.To + 1 : Step.To);
                const auto MoveOne = [&Step](auto& Vector) {
                    auto Value = std::move(Vector[static_cast<std::size_t>(Step.At)]);
                    Vector.erase(Vector.begin() + Step.At);
                    Vector.insert(Vector.begin() + Step.To, std::move(Value));
                };
                MoveOne(Visible);
                MoveOne(VisibleKeys);
                MoveOne(VisibleSigs);
                endMoveRows();
                break;
            }
            case ListDiff::Op::Kind::Insert:
                beginInsertRows({}, Step.At, Step.At + Step.Count - 1);
                Visible.insert(Visible.begin() + Step.At, NewVisible.begin() + Step.NewIndex, NewVisible.begin() + Step.NewIndex + Step.Count);
                VisibleKeys.insert(VisibleKeys.begin() + Step.At, NewKeys.begin() + Step.NewIndex, NewKeys.begin() + Step.NewIndex + Step.Count);
                VisibleSigs.insert(VisibleSigs.begin() + Step.At, NewSigs.begin() + Step.NewIndex, NewSigs.begin() + Step.NewIndex + Step.Count);
                endInsertRows();
                break;
        }
    }
    // Rows whose title, art, like or position changed in place.
    for (std::size_t I = 0; I < VisibleSigs.size(); ++I) {
        if (VisibleSigs[I] != NewSigs[I]) {
            const QModelIndex Changed = index(static_cast<int>(I));
            emit dataChanged(Changed, Changed);
        }
    }
    Visible = std::move(NewVisible);
    VisibleKeys = std::move(NewKeys);
    VisibleSigs = std::move(NewSigs);
    if (Visible.size() != OldCount) {
        emit countChanged();
    }
}

// --- Playback ---

void CollectionPageModel::PlayFrom(const int Index) {
    Engine* E = AppContext::GetEngine();
    const std::vector<Track>& All = AllTracks();
    if (!E || All.empty()) {
        return;
    }
    const QVariantMap Head = GetHeader();
    QueueContext Context;
    Context.Type = Kind == QStringLiteral("album") ? QueueContext::Kind::Album : QueueContext::Kind::Playlist;
    Context.Id = S(Head.value("playlistId").toString());
    Context.Title = S(Head.value("title").toString());
    const QueueContext::Kind Type = Context.Type;
    const std::string ContextId = Context.Id;
    E->PlayTracks(All, static_cast<std::size_t>(std::clamp<int>(Index, 0, static_cast<int>(All.size()) - 1)), std::move(Context));
    // Still loading: the queue grows with every later batch.
    if (Store) {
        Store->FollowQueue(Key, Type, ContextId, All.size());
    }
}

void CollectionPageModel::playAt(const int Row) {
    if (Row < 0 || Row >= static_cast<int>(Visible.size())) {
        return;
    }
    PlayFrom(Visible[static_cast<std::size_t>(Row)]);
}

void CollectionPageModel::shuffleAll() {
    Engine* E = AppContext::GetEngine();
    const std::vector<Track>& All = AllTracks();
    if (!E || All.empty()) {
        return;
    }
    std::mt19937 Random{std::random_device{}()};
    PlayFrom(std::uniform_int_distribution<int>(0, static_cast<int>(All.size()) - 1)(Random));
    E->Queue().SetShuffle(true);
}

void CollectionPageModel::startRadio() {
    Engine* E = AppContext::GetEngine();
    const QString PlaylistId = PlaylistIdForSearch();
    if (!E || PlaylistId.isEmpty()) {
        return;
    }
    E->PlayWatchPlaylist("RDAMPL" + S(PlaylistId), {}, [this, Self = QPointer<QObject>(this)](Result<void> R) {
        if (!R) {
            PostToGui(Self, [this, M = R.error().Message] { emit toast(tr("Couldn't start the radio: %1").arg(Q(M))); });
        }
    });
}

// --- Offline ---

void CollectionPageModel::RefreshDownloads() {
    int Count = 0;
    bool bAnyPending = false;
    for (const Track& T : AllTracks()) {
        Count += Downloads.IsDownloaded && Downloads.IsDownloaded(T.VideoId) ? 1 : 0;
        bAnyPending = bAnyPending || (Downloads.IsPending && Downloads.IsPending(T.VideoId));
    }
    // Rows read `downloaded` on demand: tell the views to read it again (only visible delegates do).
    if (!Visible.empty()) {
        emit dataChanged(index(0), index(static_cast<int>(Visible.size()) - 1), {Qt::UserRole + 1 + Downloaded});
    }
    if (Count != DownloadedCount || bAnyPending != bDownloading) {
        DownloadedCount = Count;
        bDownloading = bAnyPending;
        emit downloadsChanged();
    }
}

void CollectionPageModel::download() {
    if (!Downloads.Download) {
        return;
    }
    if (SignedIn && !SignedIn()) {
        emit toast(tr("Sign in to download music for offline listening."));
        return;
    }
    std::vector<DownloadTrack> Wanted;
    for (const Track& T : AllTracks()) {
        if (T.bIsAvailable && !T.VideoId.empty() && !(Downloads.IsDownloaded && Downloads.IsDownloaded(T.VideoId))) {
            Wanted.push_back(ToDownloadTrack(T));
        }
    }
    const bool bStillLoading = IsLoadingAll();
    bDownloadFollow = bStillLoading; // later batches are queued as they arrive
    if (Wanted.empty()) {
        return;
    }
    Downloads.Download(Wanted);
    RefreshDownloads();
    emit toast(bStillLoading ? tr("Downloading %1 tracks; the rest follow as the playlist loads").arg(Wanted.size())
                             : tr("Downloading %n track(s)", nullptr, static_cast<int>(Wanted.size())));
}

void CollectionPageModel::removeDownload() {
    if (!Downloads.Remove) {
        return;
    }
    bDownloadFollow = false;
    std::vector<std::string> Ids;
    for (const Track& T : AllTracks()) {
        Ids.push_back(T.VideoId);
    }
    // The unpin runs on an engine worker and publishes no event: refresh when it reports back, not
    // on the next event-loop turn, which can come before the inventory changed (review batch 4).
    Downloads.Remove(Ids, [this, Self = QPointer<QObject>(this)](Result<void> R) {
        PostToGui(Self, [this, M = R ? std::string() : R.error().Message] {
            RefreshDownloads();
            if (!M.empty()) {
                emit toast(tr("Couldn't remove the downloads: %1").arg(Q(M)));
            }
        });
    });
}

// --- Owner edits ---

void CollectionPageModel::SendEdits(std::vector<PlaylistEdit> Edits, const QString& What, std::function<bool()> Rollback) {
    const QString PlaylistId = GetHeader().value("playlistId").toString();
    if (!Mutator || PlaylistId.isEmpty()) {
        return;
    }
    ++PendingEdits;
    Mutator(PlaylistId, std::move(Edits), [this, Self = QPointer<QObject>(this), What, Rollback = std::move(Rollback)](Result<void> R) {
        PostToGui(Self, [this, What, Rollback, bOk = R.has_value(), M = R ? std::string() : R.error().Message] {
            PendingEdits = std::max(0, PendingEdits - 1);
            if (bOk) {
                return;
            }
            emit toast(tr("Couldn't %1: %2").arg(What, Q(M)));
            // Undo just this change when it is the only one in flight; otherwise ask the server.
            if (!(Rollback && PendingEdits == 0 && Rollback())) {
                reload(); // drop the optimistic change
            }
        });
    });
}

bool CollectionPageModel::MoveBack(const std::string& SetVideoId, const int Index) {
    CollectionStore::Entry* E = Current();
    if (!E || SetVideoId.empty()) {
        return false;
    }
    const auto It = std::ranges::find_if(E->Tracks, [&](const Track& T) { return T.SetVideoId == SetVideoId; });
    if (It == E->Tracks.end()) {
        return false;
    }
    const int From = static_cast<int>(It - E->Tracks.begin());
    const int To = std::clamp(Index, 0, static_cast<int>(E->Tracks.size()) - 1);
    if (From != To) {
        const Track Moved = *It;
        E->Tracks.erase(It);
        E->Tracks.insert(E->Tracks.begin() + To, Moved);
        if (E->Folded.size() == E->Tracks.size()) {
            QString Text = E->Folded[static_cast<std::size_t>(From)];
            E->Folded.erase(E->Folded.begin() + From);
            E->Folded.insert(E->Folded.begin() + To, std::move(Text));
        }
        Store->NotifyReset(Key); // a diff: the row slides back
    }
    return true;
}

void CollectionPageModel::rename(const QString& Title) {
    CollectionStore::Entry* E = Current();
    const QString Clean = Title.trimmed().left(150);
    if (!E || !IsEditable() || Clean.isEmpty() || Clean == E->Header.value("title").toString()) {
        return;
    }
    E->Header.insert("title", Clean);
    Store->NotifyState(Key);
    SendEdits({PlaylistEdit{.Action = PlaylistEdit::Kind::Rename, .Value = S(Clean)}}, tr("rename the playlist"));
}

void CollectionPageModel::setPrivacy(const QString& Privacy) {
    CollectionStore::Entry* E = Current();
    if (!E || !IsEditable() || (Privacy != QStringLiteral("PUBLIC") && Privacy != QStringLiteral("UNLISTED") && Privacy != QStringLiteral("PRIVATE")) ||
        Privacy == E->Header.value("privacy").toString()) {
        return;
    }
    E->Header.insert("privacy", Privacy);
    Store->NotifyState(Key);
    SendEdits({PlaylistEdit{.Action = PlaylistEdit::Kind::SetPrivacy, .Value = S(Privacy)}}, tr("change who can see the playlist"));
}

void CollectionPageModel::removeAt(const int Row) {
    CollectionStore::Entry* E = Current();
    if (!E || !IsEditable() || Row < 0 || Row >= static_cast<int>(Visible.size())) {
        return;
    }
    const int Index = Visible[static_cast<std::size_t>(Row)];
    const Track Removed = E->Tracks[static_cast<std::size_t>(Index)];
    if (Removed.SetVideoId.empty()) {
        emit toast(tr("This track can't be removed here."));
        return;
    }
    E->Tracks.erase(E->Tracks.begin() + Index);
    if (static_cast<std::size_t>(Index) < E->Folded.size()) {
        E->Folded.erase(E->Folded.begin() + Index);
    }
    E->Header.insert("trackCount", std::max(0, E->Header.value("trackCount").toInt() - 1));
    E->SourceCount = std::max(0, E->SourceCount - 1); // the next refresh then sees no change
    Store->NotifyReset(Key);
    SendEdits({PlaylistEdit{.Action = PlaylistEdit::Kind::RemoveVideo, .VideoId = Removed.VideoId, .SetVideoId = Removed.SetVideoId}}, tr("remove the track"));
}

void CollectionPageModel::move(const int From, const int To) {
    CollectionStore::Entry* E = Current();
    if (!E || !IsEditable() || !Filter.trimmed().isEmpty() || From == To || From < 0 || To < 0 || From >= static_cast<int>(E->Tracks.size()) ||
        To >= static_cast<int>(E->Tracks.size())) {
        return;
    }
    const Track Moved = E->Tracks[static_cast<std::size_t>(From)];
    if (Moved.SetVideoId.empty()) {
        return;
    }
    E->Tracks.erase(E->Tracks.begin() + From);
    E->Tracks.insert(E->Tracks.begin() + To, Moved);
    if (E->Folded.size() == E->Tracks.size()) {
        QString Text = E->Folded[static_cast<std::size_t>(From)];
        E->Folded.erase(E->Folded.begin() + From);
        E->Folded.insert(E->Folded.begin() + To, std::move(Text));
    }
    // YTM moves "before" an entry: the one now after the moved track (none = to the end).
    const std::string Before = To + 1 < static_cast<int>(E->Tracks.size()) ? E->Tracks[static_cast<std::size_t>(To + 1)].SetVideoId : std::string();
    Store->NotifyReset(Key);
    SendEdits({PlaylistEdit{.Action = PlaylistEdit::Kind::MoveBefore, .SetVideoId = Moved.SetVideoId, .BeforeSetVideoId = Before}}, tr("move the track"),
              [this, Id = Moved.SetVideoId, From] { return MoveBack(Id, From); });
}

} // namespace unsignedhx
