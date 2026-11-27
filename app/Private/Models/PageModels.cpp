#include "app/Public/Models/PageModels.h"

#include <algorithm>
#include <random>
#include <unordered_set>

#include <QCollator>

#include "app/Public/Bridge/BridgeSupport.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Library/LibraryCache.h"
#include "engine/Public/Library/SearchEngine.h"
#include "engine/Public/Queue/QueueModel.h"

namespace unsignedhx {

namespace {
    QList<QVariantMap> TrackRows(const std::vector<Track>& Tracks, Engine* EngineRef) {
        QList<QVariantMap> Rows;
        Rows.reserve(static_cast<qsizetype>(Tracks.size()));
        for (const Track& T : Tracks) {
            QVariantMap Row = Convert::ToVariant(T);
            Row.insert("playable", T.bIsAvailable && (!EngineRef || EngineRef->Playback().IsPlayable(T.VideoId)));
            Rows.push_back(std::move(Row));
        }
        return Rows;
    }

    std::vector<Track> TracksOf(const QList<QVariantMap>& Rows) {
        std::vector<Track> Out;
        Out.reserve(static_cast<std::size_t>(Rows.size()));
        for (const QVariantMap& Row : Rows) {
            Out.push_back(Convert::TrackFromVariant(Row));
        }
        return Out;
    }
} // namespace

QStringList TrackRoleKeys() {
    return {"videoId",  "title",     "artists",    "artistsText", "albumId", "albumName", "duration", "durationLabel",
            "explicit", "thumbnail", "setVideoId", "like",        "available", "playable"};
}

// --- TrackListModel ---

TrackListModel::TrackListModel(QObject* Parent) : VariantListModel(TrackRoleKeys(), Parent), Loader(DefaultLoader()) {}

void TrackListModel::SetKind(const QString& Value) {
    if (Kind == Value) {
        return;
    }
    Kind = Value;
    emit sourceChanged();
    reload();
}

void TrackListModel::SetSourceId(const QString& Value) {
    if (SourceId == Value) {
        return;
    }
    SourceId = Value;
    emit sourceChanged();
    reload();
}

TrackListModel::LoaderFn TrackListModel::DefaultLoader() {
    return [](const QString& InKind, const QString& Id, std::function<void(Result<Loaded>)> Done) {
        Engine* E = AppContext::GetEngine();
        if (!E) {
            Done(MakeError(ErrorCode::InvalidState, "no engine"));
            return;
        }
        if (InKind == QStringLiteral("album")) {
            E->GetAlbum(S(Id), [Done](Result<Album> R) {
                if (!R) {
                    Done(std::unexpected(R.error()));
                    return;
                }
                Done(Loaded{{{"title", Q(R->Title)},
                             {"subtitle", QStringLiteral("%1 • %2 • %3").arg(Q(R->Type), Convert::ArtistsText(R->Artists), Q(R->Year))},
                             {"thumbnail", Q(R->ThumbnailUrl)},
                             {"description", Q(R->Description)},
                             {"playlistId", Q(R->AudioPlaylistId)},
                             {"owned", false}},
                            std::move(R->Tracks)});
            });
            return;
        }
        const std::string PlaylistId = InKind == QStringLiteral("liked") ? std::string("LM") : S(Id);
        E->GetPlaylist(PlaylistId, [Done](Result<Playlist> R) {
            if (!R) {
                Done(std::unexpected(R.error()));
                return;
            }
            Done(Loaded{{{"title", Q(R->Title)},
                         {"subtitle", QStringLiteral("%1 • %2 tracks").arg(Q(R->Author)).arg(R->TrackCount)},
                         {"thumbnail", Q(R->ThumbnailUrl)},
                         {"description", Q(R->Description)},
                         {"playlistId", Q(R->Id)},
                         {"owned", R->bOwned}},
                        std::move(R->Tracks)});
        });
    };
}

void TrackListModel::reload() {
    if (Kind.isEmpty() || (SourceId.isEmpty() && Kind != QStringLiteral("liked")) || !Loader) {
        return;
    }
    const int ThisLoad = ++Generation;
    bLoading = true;
    Error.clear();
    emit loadingChanged();
    Loader(Kind, SourceId, [this, Self = QPointer<QObject>(this), ThisLoad](Result<Loaded> R) {
        PostToGui(Self, [this, ThisLoad, R = std::move(R)]() mutable {
            if (ThisLoad != Generation) {
                return; // a newer load superseded this one
            }
            bLoading = false;
            if (R) {
                SetTracks(R->Tracks, std::move(R->Header));
            } else {
                Error = Q(R.error().Message);
            }
            emit loadingChanged();
        });
    });
}

void TrackListModel::SetTracks(const std::vector<Track>& Tracks, QVariantMap InHeader) {
    Header = std::move(InHeader);
    SetRows(TrackRows(Tracks, AppContext::GetEngine()));
    emit headerChanged();
}

void TrackListModel::playAt(const int Index) {
    Engine* E = AppContext::GetEngine();
    if (!E || Rows.isEmpty()) {
        return;
    }
    QueueContext Context;
    Context.Type = Kind == QStringLiteral("album") ? QueueContext::Kind::Album : QueueContext::Kind::Playlist;
    Context.Id = S(Header.value("playlistId").toString());
    Context.Title = S(Header.value("title").toString());
    E->PlayTracks(TracksOf(Rows), static_cast<std::size_t>(std::clamp<int>(Index, 0, static_cast<int>(Rows.size()) - 1)), std::move(Context));
}

void TrackListModel::shuffleAll() {
    Engine* E = AppContext::GetEngine();
    if (!E || Rows.isEmpty()) {
        return;
    }
    // Start from a random track with shuffle on, so the queue stays reversible (5.1.3).
    std::mt19937 Random{std::random_device{}()};
    const int Start = std::uniform_int_distribution<int>(0, static_cast<int>(Rows.size()) - 1)(Random);
    playAt(Start);
    E->Queue().SetShuffle(true);
}

// --- ShelfPageModel ---

ShelfPageModel::ShelfPageModel(QObject* Parent)
    : VariantListModel({"title", "strapline", "moreBrowseId", "moreBrowseParams", "cards", "tracks"}, Parent), Loader(DefaultLoader()) {}

void ShelfPageModel::SetBrowseId(const QString& Value) {
    if (BrowseId == Value && !bSearch) {
        return;
    }
    BrowseId = Value;
    bSearch = false;
    emit sourceChanged();
    reload();
}

void ShelfPageModel::SetBrowseParams(const QString& Value) {
    if (ChipParams == Value && !bSearch) {
        return;
    }
    ChipParams = Value; // browse mode reuses the chip/params slot
    emit sourceChanged();
    if (!BrowseId.isEmpty()) {
        reload();
    }
}

void ShelfPageModel::search(const QString& InQuery, const QString& InChipParams) {
    Query = InQuery.trimmed();
    ChipParams = InChipParams;
    bSearch = true;
    reload();
}

void ShelfPageModel::reload() {
    ContinuationToken.clear();
    SetRows({});
    Load({});
}

ShelfPageModel::LoaderFn ShelfPageModel::DefaultLoader() {
    return [](const QString& Key, const QString& Chip, const QString& Continuation, bool bInSearch, std::function<void(Result<Loaded>)> Done) {
        Engine* E = AppContext::GetEngine();
        if (!E) {
            Done(MakeError(ErrorCode::InvalidState, "no engine"));
            return;
        }
        if (bInSearch) {
            E->Search(S(Key), S(Chip), [Done](Result<Pages::SearchResults> R) {
                if (!R) {
                    Done(std::unexpected(R.error()));
                    return;
                }
                Done(Loaded{std::move(R->Page), std::move(R->TopResult)});
            });
            return;
        }
        const auto Wrap = [Done](Result<ShelfPage> R) {
            if (!R) {
                Done(std::unexpected(R.error()));
                return;
            }
            Done(Loaded{std::move(*R), std::nullopt});
        };
        if (!Continuation.isEmpty()) {
            E->BrowseContinuation(S(Continuation), Wrap);
        } else if (!Chip.isEmpty()) {
            E->Browse(S(Key), S(Chip), Wrap);
        } else {
            E->Browse(S(Key), Wrap);
        }
    };
}

void ShelfPageModel::Load(const QString& Continuation) {
    const QString Key = bSearch ? Query : BrowseId;
    if (Key.isEmpty() || !Loader) {
        return;
    }
    const int ThisLoad = Continuation.isEmpty() ? ++Generation : Generation;
    bLoading = true;
    Error.clear();
    emit loadingChanged();
    Loader(Key, ChipParams, Continuation, bSearch, [this, Self = QPointer<QObject>(this), ThisLoad, bFirst = Continuation.isEmpty()](Result<Loaded> R) {
        PostToGui(Self, [this, ThisLoad, bFirst, R = std::move(R)]() mutable {
            if (ThisLoad != Generation) {
                YTM_LOG(LogUI, Debug, "Shelf page reply {} dropped (current load is {})", ThisLoad, Generation);
                return;
            }
            bLoading = false;
            if (!R) {
                YTM_LOG(LogUI, Warning, "Shelf page '{}' failed: {}", S(bSearch ? Query : BrowseId), R.error().ToString());
                Error = Q(R.error().Message);
                emit loadingChanged();
                return;
            }
            YTM_LOG(LogUI, Debug, "Shelf page '{}': {} shelves applied", S(bSearch ? Query : BrowseId), R->Page.Shelves.size());
            QList<QVariantMap> Shelves;
            for (const Shelf& Row : R->Page.Shelves) {
                Shelves.push_back(Convert::ToVariant(Row));
            }
            if (bFirst) {
                Title = Q(R->Page.Title);
                // A filtered search's chips point back to "all" results: keep the unfiltered
                // set for the same query, so the filter row stays put while you switch (7.9.2).
                const bool bKeepChips = bSearch && !ChipParams.isEmpty() && ChipsQuery == Query && !Chips.isEmpty();
                if (!bKeepChips) {
                    Chips.clear();
                    for (const auto& [Label, Params] : R->Page.Chips) {
                        Chips.push_back(QVariantMap{{"label", Q(Label)}, {"params", Q(Params)}});
                    }
                    ChipsQuery = bSearch ? Query : QString();
                }
                TopResult = R->TopResult ? Convert::ToVariant(*R->TopResult) : QVariantMap{};
                SetRows(std::move(Shelves));
                emit pageChanged();
            } else {
                AppendRows(Shelves);
            }
            ContinuationToken = Q(R->Page.ContinuationToken);
            emit loadingChanged();
        });
    });
}

bool ShelfPageModel::canFetchMore(const QModelIndex& Parent) const {
    // Search has no continuation call in the engine yet: Load() would re-run the same search
    // and append duplicate shelves, so search results stop at the first page.
    return !Parent.isValid() && !bSearch && !bLoading && !ContinuationToken.isEmpty();
}

void ShelfPageModel::fetchMore(const QModelIndex& Parent) {
    if (canFetchMore(Parent)) {
        Load(ContinuationToken);
    }
}

// --- QueueListModel ---

namespace {
    QStringList QueueRoleKeys() {
        QStringList Keys = TrackRoleKeys();
        Keys << "itemId" << "userAdded" << "source" << "current";
        return Keys;
    }
} // namespace

QueueListModel::QueueListModel(QObject* Parent) : VariantListModel(QueueRoleKeys(), Parent), EngineRef(AppContext::GetEngine()) {
    if (EngineRef) {
        Queue = &EngineRef->Queue();
        Subscribe(EngineRef->Events());
    }
    refresh();
}

QueueListModel::QueueListModel(QueueModel* InQueue, EventBus* InBus, QObject* Parent) : VariantListModel(QueueRoleKeys(), Parent), Queue(InQueue) {
    if (InBus) {
        Subscribe(*InBus);
    }
    refresh();
}

void QueueListModel::Subscribe(EventBus& Bus) {
    Subscriptions.push_back(Bus.Subscribe<Events::QueueChanged>([this, Self = QPointer<QObject>(this)](const Events::QueueChanged&) { PostToGui(Self, [this] { refresh(); }); }));
    // The current item moves on track changes; the revision does too, but be explicit.
    Subscriptions.push_back(Bus.Subscribe<Events::PlaybackInstance>([this, Self = QPointer<QObject>(this)](const Events::PlaybackInstance& E) {
        if (E.Event.Type == PlaybackInstanceEvent::Kind::Started) {
            PostToGui(Self, [this] { refresh(); });
        }
    }));
}

void QueueListModel::refresh() {
    if (!Queue) {
        return;
    }
    const std::uint64_t Revision = Queue->GetRevision();
    const std::vector<QueueItem> Items = Queue->GetItems();
    const int NewCurrent = Items.empty() ? -1 : static_cast<int>(Queue->GetCurrentIndex());
    if (Revision == SeenRevision && NewCurrent == CurrentIndex) {
        return;
    }
    SeenRevision = Revision;
    const int OldCurrent = CurrentIndex;
    CurrentIndex = NewCurrent;
    ContextTitle = Q(Queue->GetContext().Title);
    // Same items in the same order (a track change, a repeat-mode change): flip the two
    // "current" rows instead of resetting the model. A reset rebuilt every row and every
    // visible delegate on each track change, which froze the UI while tracks were skipping fast.
    bool bSameItems = static_cast<qsizetype>(Items.size()) == Rows.size();
    for (std::size_t I = 0; bSameItems && I < Items.size(); ++I) {
        bSameItems = Rows[static_cast<qsizetype>(I)].value("itemId").toString() == QString::number(Items[I].ItemId);
    }
    if (bSameItems) {
        for (const int Index : {OldCurrent, NewCurrent}) {
            if (Index >= 0 && Index < Rows.size() && Rows[Index].value("current").toBool() != (Index == NewCurrent)) {
                QVariantMap Row = Rows[Index];
                Row.insert("current", Index == NewCurrent);
                SetRow(Index, std::move(Row));
            }
        }
        emit refreshed();
        return;
    }
    QList<QVariantMap> NewRows;
    NewRows.reserve(static_cast<qsizetype>(Items.size()));
    for (std::size_t I = 0; I < Items.size(); ++I) {
        QVariantMap Row = Convert::ToVariant(Items[I].Song);
        Row.insert("playable", !EngineRef || EngineRef->Playback().IsPlayable(Items[I].Song.VideoId));
        Row.insert("itemId", QString::number(Items[I].ItemId));
        Row.insert("userAdded", Items[I].bUserAdded);
        Row.insert("source", Q(Items[I].Source));
        Row.insert("current", static_cast<int>(I) == CurrentIndex);
        NewRows.push_back(std::move(Row));
    }
    // Edits arrive as the rows that changed, so the queue views animate a move, a removal or an
    // insertion (ADR-0153); a new queue or a shuffle still resets in one go.
    ApplyRows(std::move(NewRows), QStringLiteral("itemId"));
    emit refreshed();
}

bool QueueListModel::IsShuffled() const {
    return Queue && Queue->IsShuffled();
}

QString QueueListModel::GetRepeat() const {
    if (!Queue) {
        return QStringLiteral("off");
    }
    switch (Queue->GetRepeat()) {
        case RepeatMode::Off: return QStringLiteral("off");
        case RepeatMode::All: return QStringLiteral("all");
        case RepeatMode::One: return QStringLiteral("one");
    }
    return QStringLiteral("off");
}

void QueueListModel::playIndex(const int Index) {
    if (EngineRef && Index >= 0) {
        EngineRef->Playback().PlayIndex(static_cast<std::size_t>(Index));
    }
}

void QueueListModel::remove(const int Index) {
    if (Queue && Index >= 0 && Queue->Remove(static_cast<std::size_t>(Index))) {
        refresh();
    }
}

void QueueListModel::move(const int From, const int To) {
    if (Queue && From >= 0 && To >= 0 && Queue->Move(static_cast<std::size_t>(From), static_cast<std::size_t>(To))) {
        refresh();
    }
}

void QueueListModel::clearUpcoming() {
    if (Queue) {
        Queue->ClearUpcoming();
        refresh();
    }
}

void QueueListModel::setShuffle(const bool bEnabled) {
    if (Queue && Queue->IsShuffled() != bEnabled) {
        Queue->SetShuffle(bEnabled);
        refresh();
    }
}

void QueueListModel::setRepeat(const QString& Mode) {
    if (!Queue) {
        return;
    }
    Queue->SetRepeat(Mode == QStringLiteral("all") ? RepeatMode::All : Mode == QStringLiteral("one") ? RepeatMode::One : RepeatMode::Off);
    SeenRevision = ~0ull; // repeat doesn't bump the revision; force the notify
    refresh();
}

void QueueListModel::playNext(const QVariantList& Tracks) {
    if (!Queue) {
        return;
    }
    std::vector<Track> List;
    for (const QVariant& T : Tracks) {
        List.push_back(Convert::TrackFromVariant(T.toMap()));
    }
    Queue->PlayNext(List);
    refresh();
}

void QueueListModel::addToQueue(const QVariantList& Tracks) {
    if (!Queue) {
        return;
    }
    std::vector<Track> List;
    for (const QVariant& T : Tracks) {
        List.push_back(Convert::TrackFromVariant(T.toMap()));
    }
    Queue->AddToQueue(List);
    refresh();
}

// --- LibraryModel ---

namespace {
    QStringList LibraryRoleKeys() {
        QStringList Keys{"kind", "title", "subtitle", "browseId", "videoId", "playlistId", "thumbnail", "artists", "year", "explicit", "trackCount"};
        for (const QString& Key : TrackRoleKeys()) {
            if (!Keys.contains(Key)) {
                Keys << Key; // the songs section shares the model, so its track roles exist too
            }
        }
        return Keys;
    }

    QList<QVariantMap> PlaylistCards(const LibrarySnapshot& Library) {
        // Liked songs first, as in YTM.
        std::vector<const Playlist*> Ordered;
        for (const Playlist& P : Library.Playlists) {
            Ordered.push_back(&P);
        }
        std::stable_partition(Ordered.begin(), Ordered.end(), [](const Playlist* P) { return P->Id == "LM"; });
        QList<QVariantMap> Rows;
        for (const Playlist* P : Ordered) {
            Rows.push_back(QVariantMap{{"kind", QStringLiteral("playlist")},
                                       {"title", P->Id == "LM" ? QStringLiteral("Liked music") : Q(P->Title)},
                                       {"subtitle", Q(P->Author)},
                                       {"browseId", QStringLiteral("VL") + Q(P->Id)},
                                       {"playlistId", Q(P->Id)},
                                       {"thumbnail", Q(P->ThumbnailUrl)},
                                       {"trackCount", P->TrackCount}});
        }
        return Rows;
    }

    QList<QVariantMap> CardRows(const std::vector<Card>& Cards) {
        QList<QVariantMap> Rows;
        Rows.reserve(static_cast<qsizetype>(Cards.size()));
        for (const Card& C : Cards) {
            Rows.push_back(Convert::ToVariant(C));
        }
        return Rows;
    }

    /** Every library track once: liked songs first, then the playlists in library order. */
    std::vector<Track> LibrarySongs(const LibrarySnapshot& Library) {
        std::vector<const Playlist*> Ordered;
        for (const Playlist& P : Library.Playlists) {
            Ordered.push_back(&P);
        }
        std::stable_partition(Ordered.begin(), Ordered.end(), [](const Playlist* P) { return P->Id == "LM"; });
        std::unordered_set<std::string> Seen;
        std::vector<Track> Out;
        for (const Playlist* P : Ordered) {
            for (const Track& T : P->Tracks) {
                if (!T.VideoId.empty() && Seen.insert(T.VideoId).second) {
                    Out.push_back(T);
                }
            }
        }
        return Out;
    }

    /** Card filter: every query token prefixes a token of title + subtitle (the SearchEngine tokeniser, so case and diacritics fold). */
    bool CardMatches(const QVariantMap& Row, const std::vector<std::string>& QueryTokens, const std::string& NormalisedQuery) {
        const std::string Text = S(Row.value("title").toString() + QStringLiteral(" ") + Row.value("subtitle").toString());
        if (QueryTokens.empty()) {
            // Only stop words ("the"): fall back to a plain folded substring match.
            return SearchEngine::Normalise(Text).find(NormalisedQuery) != std::string::npos;
        }
        const std::vector<std::string> Tokens = SearchEngine::Tokenise(Text);
        return std::ranges::all_of(QueryTokens, [&](const std::string& Q) {
            return std::ranges::any_of(Tokens, [&](const std::string& T) { return T.starts_with(Q); });
        });
    }

    void SortRows(QList<QVariantMap>& Rows, const QString& Sort, const bool bSongs) {
        if (Sort.isEmpty() || Sort == QStringLiteral("default")) {
            return;
        }
        QCollator Collator;
        Collator.setCaseSensitivity(Qt::CaseInsensitive);
        Collator.setNumericMode(true);
        const auto ByKey = [&](const char* Key, const bool bDescending) {
            std::stable_sort(Rows.begin(), Rows.end(), [&](const QVariantMap& A, const QVariantMap& B) {
                const int C = Collator.compare(A.value(Key).toString(), B.value(Key).toString());
                return bDescending ? C > 0 : C < 0;
            });
        };
        if (Sort == QStringLiteral("title")) {
            ByKey("title", false);
        } else if (Sort == QStringLiteral("titleDesc")) {
            ByKey("title", true);
        } else if (Sort == QStringLiteral("artist")) {
            ByKey(bSongs ? "artistsText" : "subtitle", false);
        } else if (Sort == QStringLiteral("album")) {
            ByKey(bSongs ? "albumName" : "title", false);
        } else if (Sort == QStringLiteral("year")) {
            ByKey("year", true); // newest first
        }
    }
} // namespace

LibraryModel::LibraryModel(QObject* Parent) : VariantListModel(LibraryRoleKeys(), Parent), EngineRef(AppContext::GetEngine()) {
    if (EngineRef) {
        SongSearch = [E = EngineRef](const std::string& Query) { return E->SearchLibrary(Query, {}, 500); };
        SubscribeTo(EngineRef->Events());
    }
    Refresh();
}

void LibraryModel::SubscribeTo(EventBus& Bus) {
    Subscriptions.push_back(Bus.Subscribe<Events::LibraryUpdated>([this, Self = QPointer<QObject>(this)](const Events::LibraryUpdated& E) {
        PostToGui(Self, [this, Library = E.Library] {
            if (Library) {
                Snapshot = Library; // the published snapshot itself: a mutation's edit shows in the same frame
                Rebuild();
            }
        });
    }));
}

void LibraryModel::SetSection(const QString& Value) {
    if (Section == Value) {
        return;
    }
    Section = Value;
    emit sectionChanged();
    Rebuild();
}

void LibraryModel::SetFilter(const QString& Value) {
    if (Filter == Value) {
        return;
    }
    Filter = Value;
    emit filterChanged();
    Rebuild();
}

void LibraryModel::SetSort(const QString& Value) {
    if (Sort == Value) {
        return;
    }
    Sort = Value;
    emit sortChanged();
    Rebuild();
}

void LibraryModel::Refresh() {
    if (EngineRef) {
        Snapshot = EngineRef->GetLibrary();
        Rebuild();
    }
}

void LibraryModel::Show(const LibrarySnapshot& Library) {
    Snapshot = std::make_shared<LibrarySnapshot>(Library);
    Rebuild();
}

void LibraryModel::Rebuild() {
    if (!Snapshot) {
        TotalCount = 0;
        SetRows({});
        return;
    }
    const LibrarySnapshot& Library = *Snapshot;
    const QString Query = Filter.trimmed();
    const bool bSongs = Section == QStringLiteral("songs");
    QList<QVariantMap> NewRows;
    if (bSongs) {
        const std::vector<Track> All = LibrarySongs(Library);
        TotalCount = static_cast<int>(All.size());
        if (Query.isEmpty() || !SongSearch) {
            NewRows = TrackRows(All, EngineRef);
        } else {
            std::vector<Track> Hits;
            for (LibraryHit& Hit : SongSearch(S(Query))) {
                Hits.push_back(std::move(Hit.Song));
            }
            NewRows = TrackRows(Hits, EngineRef);
        }
    } else {
        if (Section == QStringLiteral("playlists")) {
            NewRows = PlaylistCards(Library);
        } else if (Section == QStringLiteral("albums")) {
            NewRows = CardRows(Library.Albums);
        } else if (Section == QStringLiteral("artists")) {
            NewRows = CardRows(Library.Artists);
        } else if (Section == QStringLiteral("subscriptions")) {
            NewRows = CardRows(Library.Subscriptions);
        } else if (Section == QStringLiteral("all")) {
            NewRows = PlaylistCards(Library) + CardRows(Library.Albums) + CardRows(Library.Artists);
        }
        TotalCount = static_cast<int>(NewRows.size());
        if (!Query.isEmpty()) {
            const std::string Q8 = S(Query);
            const std::vector<std::string> Tokens = SearchEngine::Tokenise(Q8);
            const std::string Normalised = SearchEngine::Normalise(Q8);
            NewRows.removeIf([&](const QVariantMap& Row) { return !CardMatches(Row, Tokens, Normalised); });
        }
    }
    SortRows(NewRows, Sort, bSongs);
    SetRows(std::move(NewRows)); // emits countChanged, which totalCount shares
}

void LibraryModel::playAt(const int Index) {
    Engine* E = AppContext::GetEngine();
    if (!E || Rows.isEmpty() || Section != QStringLiteral("songs")) {
        return;
    }
    QueueContext Context;
    Context.Type = QueueContext::Kind::Playlist;
    Context.Title = Filter.trimmed().isEmpty() ? "Your library" : S(QStringLiteral("Library: “%1”").arg(Filter.trimmed()));
    E->PlayTracks(TracksOf(Rows), static_cast<std::size_t>(std::clamp<int>(Index, 0, static_cast<int>(Rows.size()) - 1)), std::move(Context));
}

void LibraryModel::shuffleAll() {
    Engine* E = AppContext::GetEngine();
    if (!E || Rows.isEmpty()) {
        return;
    }
    std::mt19937 Random{std::random_device{}()};
    playAt(std::uniform_int_distribution<int>(0, static_cast<int>(Rows.size()) - 1)(Random));
    E->Queue().SetShuffle(true);
}

} // namespace unsignedhx
