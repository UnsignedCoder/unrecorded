#include "app/Public/Models/CollectionStore.h"

#include <algorithm>

#include <QCoreApplication>
#include <QDateTime>
#include <QPointer>

#include "app/Public/Bridge/BridgeSupport.h"
#include "app/Public/Models/PageModels.h"
#include "engine/Public/Cache/ArtworkIdentity.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Library/LibraryCache.h"

namespace unsignedhx {

namespace {
    /** No collection grows past this (a runaway continuation chain stops here). */
    constexpr std::size_t MaxTracksPerCollection = 25'000;

    /** "1 hr 5 min" / "42 min" from a total in seconds (used when YTM gave no label). */
    QString TotalDuration(const std::vector<Track>& Tracks) {
        long long Seconds = 0;
        for (const Track& T : Tracks) {
            Seconds += T.DurationSeconds;
        }
        if (Seconds <= 0) {
            return {};
        }
        const long long Hours = Seconds / 3600;
        const long long Minutes = (Seconds % 3600 + 59) / 60;
        return Hours > 0 ? QStringLiteral("%1 hr %2 min").arg(Hours).arg(Minutes) : QStringLiteral("%1 min").arg(Minutes);
    }

    QVariantList ShelvesOf(const std::vector<Shelf>& Shelves) {
        QVariantList Out;
        for (const Shelf& S : Shelves) {
            Out.push_back(Convert::ToVariant(S));
        }
        return Out;
    }

    /** The page header of a playlist (network or synced library copy). */
    QVariantMap PlaylistHeader(const Playlist& P, const bool bLiked) {
        return {{"kind", QStringLiteral("playlist")},
                {"title", bLiked ? QStringLiteral("Liked music") : Q(P.Title)},
                {"typeLabel", QStringLiteral("Playlist")},
                {"owner", Q(P.Author)},
                {"ownerId", Q(P.AuthorId)},
                {"year", Q(P.Year)},
                {"trackCount", P.TrackCount > 0 ? P.TrackCount : static_cast<int>(P.Tracks.size())},
                {"durationLabel", Q(P.DurationLabel)},
                {"description", Q(P.Description)},
                {"thumbnail", Q(P.ThumbnailUrl)},
                {"playlistId", Q(P.Id)},
                {"privacy", Q(P.Privacy)},
                {"explicit", false},
                {"owned", P.bOwned && !bLiked}, // liked songs aren't renamed or reordered
                {"moreShelves", QVariantList{}}};
    }

    std::vector<QString> FoldAll(const std::vector<Track>& Tracks) {
        std::vector<QString> Out;
        Out.reserve(Tracks.size());
        for (const Track& T : Tracks) {
            Out.push_back(CollectionStore::Haystack(T));
        }
        return Out;
    }

    std::int64_t NowMs() { return QDateTime::currentMSecsSinceEpoch(); }

    /**
     * A refresh's header keeps the cover and the "More" shelves' artwork already shown when they
     * are the same pictures under new URLs (ADR-0213), so the header compares equal.
     */
    void KeepShownHeaderArt(const QVariantMap& Shown, QVariantMap& Fresh) {
        const QString Was = Shown.value("thumbnail").toString();
        if (!Was.isEmpty() && ShelfPageModel::SameArtwork(Was, Fresh.value("thumbnail").toString())) {
            Fresh.insert("thumbnail", Was);
        }
        const QVariantList WasShelves = Shown.value("moreShelves").toList();
        QVariantList NowShelves = Fresh.value("moreShelves").toList();
        if (WasShelves.isEmpty() || NowShelves.isEmpty()) {
            return;
        }
        QList<QVariantMap> ShownRows, FreshRows;
        for (const QVariant& V : WasShelves) {
            ShownRows.push_back(V.toMap());
        }
        for (const QVariant& V : NowShelves) {
            FreshRows.push_back(V.toMap());
        }
        ShelfPageModel::KeepShownArtwork(ShownRows, FreshRows);
        NowShelves.clear();
        for (const QVariantMap& Row : FreshRows) {
            NowShelves.push_back(Row);
        }
        Fresh.insert("moreShelves", NowShelves);
    }

    /** Carries a result plus its folded text across to the GUI thread. */
    template <typename T>
    struct Folded {
        Result<T> Value;
        std::vector<QString> Text;
    };
} // namespace

CollectionStore::CollectionStore(QObject* Parent)
    : QObject(Parent), Loader(DefaultLoader()), Continuation(DefaultContinuation()), LibraryLookup(DefaultLibraryLookup()), QueueExtend(DefaultQueueExtender()) {}

CollectionStore::~CollectionStore() = default;

CollectionStore& CollectionStore::Instance() {
    static QPointer<CollectionStore> Shared;
    if (!Shared) {
        Shared = new CollectionStore(QCoreApplication::instance());
        if (Engine* E = AppContext::GetEngine()) {
            Shared->LastLibrary = E->GetLibrary();
            Shared->AttachToLibraryUpdates(E->Events());
        }
    }
    return *Shared;
}

void CollectionStore::AttachToLibraryUpdates(EventBus& Bus) {
    Subscriptions.push_back(Bus.Subscribe<Events::LibraryUpdated>([this, Self = QPointer<QObject>(this)](const Events::LibraryUpdated& E) {
        PostToGui(Self, [this, Library = E.Library] { (void)FollowLibrary(Library); });
    }));
}

QStringList CollectionStore::FollowLibrary(std::shared_ptr<const LibrarySnapshot> Next) {
    QStringList Replaced;
    if (!Next) {
        return Replaced;
    }
    const std::shared_ptr<const LibrarySnapshot> Previous = std::exchange(LastLibrary, Next);
    const auto SameEntries = [](const std::vector<Track>& A, const std::vector<Track>& B) {
        return A.size() == B.size() &&
               std::equal(A.begin(), A.end(), B.begin(), [](const Track& X, const Track& Y) { return X.VideoId == Y.VideoId && X.SetVideoId == Y.SetVideoId; });
    };
    for (auto& [Key, Owned] : Entries) {
        Entry& E = *Owned;
        if (E.Kind == QStringLiteral("album") || E.bLoadingFirst || E.bFetching || E.bRefreshing || !E.Error.isEmpty()) {
            continue; // albums aren't in the library; a load in flight brings fresher data itself
        }
        const std::string Id = E.Kind == QStringLiteral("liked") ? std::string("LM") : S(E.Id);
        const Playlist* Now = Next->FindPlaylist(Id);
        if (!Now) {
            continue;
        }
        const Playlist* Before = Previous ? Previous->FindPlaylist(Id) : nullptr;
        const bool bChangedInLibrary = !Before || Before->TrackCount != Now->TrackCount || Before->Title != Now->Title || !SameEntries(Before->Tracks, Now->Tracks);
        // YTM counts a few unavailable tracks it doesn't list (the same tolerance as the sync).
        const long long Missing = static_cast<long long>(Now->TrackCount) - static_cast<long long>(Now->Tracks.size());
        const bool bWhole = !Now->Tracks.empty() && Missing <= std::max(2LL, static_cast<long long>(Now->TrackCount) / 50);
        if (!bChangedInLibrary || !bWhole) {
            continue;
        }
        if (SameEntries(E.Tracks, Now->Tracks)) {
            if (E.Header.value("trackCount").toInt() != Now->TrackCount && Now->TrackCount > 0) {
                E.Header.insert("trackCount", Now->TrackCount); // same rows, new count (unlisted tracks)
                E.SourceCount = Now->TrackCount;
                emit stateChanged(Key);
            }
            continue;
        }
        std::vector<Track> Followed = Now->Tracks;
        ArtworkIdentity::KeepShown(E.Tracks, Followed); // ADR-0213
        E.Tracks = std::move(Followed);
        E.Folded = FoldAll(E.Tracks);
        E.Header.insert("trackCount", Now->TrackCount > 0 ? Now->TrackCount : static_cast<int>(E.Tracks.size()));
        if (E.Kind != QStringLiteral("liked") && !Now->Title.empty()) {
            E.Header.insert("title", Q(Now->Title));
        }
        E.SourceCount = E.Header.value("trackCount").toInt();
        E.bComplete = true;
        E.Generation = ++NextGeneration; // nothing older lands on top of it
        Replaced.push_back(Key);
        emit reset(Key);
    }
    return Replaced;
}

QString CollectionStore::KeyOf(const QString& Kind, const QString& Id) {
    return Kind == QStringLiteral("liked") ? QStringLiteral("liked:LM") : Kind + QLatin1Char(':') + Id;
}

CollectionStore::Entry* CollectionStore::Find(const QString& Key) {
    const auto It = Entries.find(Key);
    return It == Entries.end() ? nullptr : It->second.get();
}

const CollectionStore::Entry* CollectionStore::Find(const QString& Key) const {
    const auto It = Entries.find(Key);
    return It == Entries.end() ? nullptr : It->second.get();
}

QString CollectionStore::Fold(const QString& Text) {
    const QString Decomposed = Text.normalized(QString::NormalizationForm_KD).toCaseFolded();
    QString Out;
    Out.reserve(Decomposed.size());
    for (const QChar C : Decomposed) {
        if (C.category() != QChar::Mark_NonSpacing) {
            Out.append(C);
        }
    }
    return Out;
}

QString CollectionStore::Haystack(const Track& T) {
    return Fold(Q(T.Title) + QLatin1Char(' ') + Convert::ArtistsText(T.Artists) + QLatin1Char(' ') + Q(T.Album.Name));
}

// --- Engine defaults ---

CollectionStore::LoaderFn CollectionStore::DefaultLoader() {
    return [](const QString& Kind, const QString& Id, std::function<void(Result<CollectionLoaded>)> Done) {
        Engine* E = AppContext::GetEngine();
        if (!E) {
            Done(MakeError(ErrorCode::InvalidState, "no engine"));
            return;
        }
        if (Kind == QStringLiteral("album")) {
            E->GetAlbum(S(Id), [Done](Result<Album> R) {
                if (!R) {
                    Done(std::unexpected(R.error()));
                    return;
                }
                QVariantMap H = AlbumHeader(*R);
                Done(CollectionLoaded{std::move(H), std::move(R->Tracks), {}}); // album pages list every track
            });
            return;
        }
        const bool bLiked = Kind == QStringLiteral("liked");
        E->GetPlaylistFirstPage(bLiked ? std::string("LM") : S(Id), [Done, bLiked](Result<Playlist> R) {
            if (!R) {
                Done(std::unexpected(R.error()));
                return;
            }
            QVariantMap H = PlaylistHeader(*R, bLiked);
            Done(CollectionLoaded{std::move(H), std::move(R->Tracks), std::move(R->ContinuationToken)});
        });
    };
}

CollectionStore::ContinuationFn CollectionStore::DefaultContinuation() {
    return [](const std::string& Token, std::function<void(Result<CollectionBatch>)> Done) {
        Engine* E = AppContext::GetEngine();
        if (!E) {
            Done(MakeError(ErrorCode::InvalidState, "no engine"));
            return;
        }
        E->GetPlaylistContinuation(Token, [Done](Result<Playlist> R) {
            if (!R) {
                Done(std::unexpected(R.error()));
                return;
            }
            Done(CollectionBatch{std::move(R->Tracks), std::move(R->ContinuationToken)});
        });
    };
}

QVariantMap CollectionStore::AlbumHeader(const Album& Value) {
    return {{"kind", QStringLiteral("album")},
            {"title", Q(Value.Title)},
            {"typeLabel", Value.Type.empty() ? QStringLiteral("Album") : Q(Value.Type)},
            {"artists", Convert::ToVariant(Value.Artists)},
            {"artistsText", Convert::ArtistsText(Value.Artists)},
            {"owner", Convert::ArtistsText(Value.Artists)},
            {"ownerId", Value.Artists.empty() ? QString() : Q(Value.Artists.front().Id)},
            {"year", Q(Value.Year)},
            {"trackCount", Value.TrackCount > 0 ? Value.TrackCount : static_cast<int>(Value.Tracks.size())},
            {"durationLabel", Value.DurationLabel.empty() ? TotalDuration(Value.Tracks) : Q(Value.DurationLabel)},
            {"description", Q(Value.Description)},
            {"thumbnail", Q(Value.ThumbnailUrl)},
            {"playlistId", Q(Value.AudioPlaylistId)},
            {"explicit", Value.bExplicit},
            {"owned", false},
            {"moreShelves", ShelvesOf(Value.MoreShelves)}};
}

CollectionStore::LibraryLookupFn CollectionStore::DefaultLibraryLookup() {
    return [](const QString& Kind, const QString& Id) -> std::optional<CollectionLoaded> {
        Engine* E = AppContext::GetEngine();
        if (!E) {
            return std::nullopt;
        }
        if (Kind == QStringLiteral("album")) {
            // v19 (ADR-0211): the album as the engine kept it from an earlier open, on disk.
            std::optional<CachedAlbum> Cached = E->GetCachedAlbum(S(Id));
            if (!Cached || Cached->Value.Tracks.empty()) {
                return std::nullopt;
            }
            QVariantMap Header = AlbumHeader(Cached->Value);
            CollectionLoaded Out{std::move(Header), std::move(Cached->Value.Tracks), {}};
            Out.Origin = QStringLiteral("disk");
            Out.FetchedAtMs = Cached->SavedAtMs;
            return Out;
        }
        const bool bLiked = Kind == QStringLiteral("liked");
        const std::shared_ptr<const LibrarySnapshot> Library = E->GetLibrary();
        const Playlist* P = Library ? Library->FindPlaylist(bLiked ? std::string("LM") : S(Id)) : nullptr;
        if (!P || P->Tracks.empty()) {
            return std::nullopt;
        }
        return CollectionLoaded{PlaylistHeader(*P, bLiked), P->Tracks, {}};
    };
}

CollectionStore::QueueExtendFn CollectionStore::DefaultQueueExtender() {
    return [](const QueueContext::Kind Type, const std::string& ContextId, const std::vector<Track>& Tracks) {
        Engine* E = AppContext::GetEngine();
        return E && E->Queue().ExtendContext(Type, ContextId, Tracks);
    };
}

// --- Lifecycle ---

CollectionStore::Entry& CollectionStore::Create(const QString& Key, const QString& Kind, const QString& Id) {
    auto Made = std::make_unique<Entry>();
    Made->Kind = Kind;
    Made->Id = Kind == QStringLiteral("liked") ? QStringLiteral("LM") : Id;
    Made->LastUsed = ++UseClock;
    Entry& Out = *Made;
    Entries[Key] = std::move(Made);
    Evict();
    return Out;
}

void CollectionStore::Evict() {
    std::size_t Total = 0;
    for (const auto& [Key, E] : Entries) {
        Total += E->Tracks.size();
    }
    while (Entries.size() > MaxEntries || Total > MaxTracks) {
        auto Oldest = Entries.end();
        for (auto It = Entries.begin(); It != Entries.end(); ++It) {
            const Entry& E = *It->second;
            // The newest entry is the one being opened right now: never evict it.
            const bool bBusy = E.Refs > 0 || E.bLoadingFirst || E.bFetching || E.bRefreshing || It->first == Following.Key || E.LastUsed == UseClock;
            if (!bBusy && (Oldest == Entries.end() || E.LastUsed < Oldest->second->LastUsed)) {
                Oldest = It;
            }
        }
        if (Oldest == Entries.end()) {
            return; // everything left is in use
        }
        Total -= Oldest->second->Tracks.size();
        Entries.erase(Oldest);
    }
}

void CollectionStore::Retain(const QString& Key) {
    if (Entry* E = Find(Key)) {
        ++E->Refs;
        E->LastUsed = ++UseClock;
    }
}

void CollectionStore::Release(const QString& Key) {
    if (Entry* E = Find(Key)) {
        E->Refs = std::max(0, E->Refs - 1);
    }
    Evict();
}

QString CollectionStore::Open(const QString& Kind, const QString& Id) {
    const QString Key = KeyOf(Kind, Id);
    if (Entry* E = Find(Key)) {
        E->LastUsed = ++UseClock;
        if (E->bLoadingFirst || E->bFetching || E->bRefreshing) {
            return Key; // already on it
        }
        if (!E->Error.isEmpty()) {
            Reload(Key); // the last attempt failed: try again
        } else if (!E->FetchError.isEmpty()) {
            Resume(Key);
        } else if (E->bComplete && NowMs() - E->LastRefreshMs >= RefreshIntervalMs) {
            E->Origin = QStringLiteral("memory");
            FetchFirst(Key, true);
        }
        return Key;
    }
    Entry& E = Create(Key, Kind, Id);
    if (std::optional<CollectionLoaded> Library = LibraryLookup ? LibraryLookup(Kind, Id) : std::nullopt) {
        E.Header = std::move(Library->Header);
        E.Tracks = std::move(Library->Tracks);
        E.Folded = FoldAll(E.Tracks);
        E.SourceCount = E.Header.value("trackCount").toInt();
        E.Origin = Library->Origin;
        // A copy synced before 2026-11-26 stopped at 100 tracks (the continuation token moved):
        // show it at once, but load the whole list like a first visit. (An album lists every track.)
        const bool bDisk = E.Origin == QStringLiteral("disk");
        const bool bShort = !bDisk && static_cast<int>(E.Tracks.size()) < E.SourceCount;
        E.bComplete = !bShort;
        E.bFetchedWhole = bDisk;
        emit reset(Key);
        if (bDisk && Library->FetchedAtMs > 0 && NowMs() - Library->FetchedAtMs < DiskFreshForMs) {
            E.LastRefreshMs = Library->FetchedAtMs; // fresh: no request (CONTRIBUTING.md rule 6); the next open past the interval refreshes
            emit stateChanged(Key);
            return Key;
        }
        FetchFirst(Key, !bShort);
        return Key;
    }
    E.Origin = QStringLiteral("network");
    FetchFirst(Key, false);
    return Key;
}

void CollectionStore::Reload(const QString& Key) {
    Entry* E = Find(Key);
    if (!E || !Loader) {
        return;
    }
    E->Generation = ++NextGeneration; // anything still in flight is ignored
    E->bFetching = E->bRefreshing = false;
    E->Staging.clear();
    E->StagingFolded.clear();
    E->Error.clear();
    E->FetchError.clear();
    FetchFirst(Key, false);
}

void CollectionStore::Resume(const QString& Key) {
    Entry* E = Find(Key);
    if (!E || E->bFetching) {
        return;
    }
    if (E->ResumeToken.empty()) {
        Reload(Key); // the first batch itself failed: start over
        return;
    }
    E->FetchError.clear();
    E->bFetching = true;
    emit stateChanged(Key);
    FetchNext(Key, E->Generation, E->ResumeToken, false);
}

QString CollectionStore::Put(const QString& Kind, const QString& Id, QVariantMap Header, std::vector<Track> Tracks) {
    const QString Key = KeyOf(Kind, Id);
    Entry* E = Find(Key);
    if (!E) {
        E = &Create(Key, Kind, Id);
    }
    E->Generation = ++NextGeneration;
    E->Header = std::move(Header);
    E->Tracks = std::move(Tracks);
    E->Folded = FoldAll(E->Tracks);
    E->SourceCount = E->Header.value("trackCount").toInt();
    E->Origin = QStringLiteral("memory");
    E->bLoadingFirst = E->bFetching = E->bRefreshing = false;
    E->bComplete = true;
    E->bFetchedWhole = true;
    E->Error.clear();
    E->FetchError.clear();
    E->LastRefreshMs = NowMs();
    emit reset(Key);
    emit stateChanged(Key);
    return Key;
}

void CollectionStore::NotifyReset(const QString& Key) {
    emit reset(Key);
    emit stateChanged(Key);
}

void CollectionStore::NotifyState(const QString& Key) {
    emit stateChanged(Key);
}

// --- Fetching ---

void CollectionStore::FetchFirst(const QString& Key, const bool bRefresh) {
    Entry* E = Find(Key);
    if (!E || !Loader) {
        return;
    }
    const std::uint64_t Generation = E->Generation = ++NextGeneration;
    E->LastRefreshMs = NowMs();
    if (bRefresh) {
        E->bRefreshing = true;
    } else {
        E->bLoadingFirst = E->Tracks.empty();
        E->bFetching = !E->Tracks.empty(); // a short copy is on screen: show "Loading all N songs…" from now
        E->bComplete = false;
    }
    emit stateChanged(Key);
    Loader(E->Kind, E->Id, [this, Self = QPointer<QObject>(this), Key, Generation, bRefresh](Result<CollectionLoaded> R) {
        // Fold on the delivering (engine worker) thread, not the GUI thread.
        auto Carried = std::make_shared<Folded<CollectionLoaded>>(Folded<CollectionLoaded>{std::move(R), {}});
        if (Carried->Value) {
            Carried->Text = FoldAll(Carried->Value->Tracks);
        }
        PostToGui(Self, [this, Key, Generation, bRefresh, Carried] {
            Entry* E = Find(Key);
            if (!E || E->Generation != Generation) {
                return; // superseded or evicted
            }
            Result<CollectionLoaded>& Got = Carried->Value;
            if (!Got) {
                YTM_LOG(LogUI, Warning, "Collection '{}' failed: {}", S(Key), Got.error().ToString());
                E->bLoadingFirst = false;
                E->bRefreshing = false;
                E->bFetching = false;
                if (!bRefresh && E->Tracks.empty()) {
                    E->Error = Q(Got.error().Message);
                } else if (!bRefresh) {
                    E->FetchError = Q(Got.error().Message); // a copy is on screen: keep it, offer a retry
                    E->ResumeToken.clear();
                }
                emit stateChanged(Key); // a failed refresh keeps the copy that's shown
                return;
            }
            const int NewCount = Got->Header.value("trackCount").toInt();
            if (bRefresh) {
                // Unchanged (same count, same first tracks): keep what's shown, take the new header.
                const std::size_t Prefix = std::min(Got->Tracks.size(), E->Tracks.size());
                const bool bSamePrefix = std::equal(Got->Tracks.begin(), Got->Tracks.begin() + static_cast<std::ptrdiff_t>(Prefix), E->Tracks.begin(),
                                                    [](const Track& A, const Track& B) { return A.VideoId == B.VideoId; });
                // A list that never followed every continuation must also be as long as YTM says.
                const bool bWhole = E->bFetchedWhole || static_cast<int>(E->Tracks.size()) >= NewCount;
                KeepShownHeaderArt(E->Header, Got->Header);
                if (NewCount == E->SourceCount && bSamePrefix && bWhole && (Got->ContinuationToken.empty() ? Got->Tracks.size() == E->Tracks.size() : true)) {
                    E->Header = std::move(Got->Header);
                    E->bRefreshing = false;
                    Finish(*E, Key, false, false);
                    return;
                }
                // Changed: fetch the whole list into a staging copy and swap it in at the end.
                E->Header = std::move(Got->Header);
                E->SourceCount = NewCount;
                E->Staging = std::move(Got->Tracks);
                E->StagingFolded = std::move(Carried->Text);
                if (Got->ContinuationToken.empty()) {
                    Finish(*E, Key, true, true);
                } else {
                    FetchNext(Key, Generation, Got->ContinuationToken, true);
                }
                emit stateChanged(Key);
                return;
            }
            E->Header = std::move(Got->Header);
            E->SourceCount = NewCount;
            E->Tracks = std::move(Got->Tracks);
            E->Folded = std::move(Carried->Text);
            E->bLoadingFirst = false;
            E->Error.clear();
            emit reset(Key);
            if (Got->ContinuationToken.empty()) {
                Finish(*E, Key, false, true);
            } else {
                E->bFetching = true;
                FetchNext(Key, Generation, Got->ContinuationToken, false);
            }
            emit stateChanged(Key);
        });
    });
}

void CollectionStore::FetchNext(const QString& Key, const std::uint64_t Generation, const std::string& Token, const bool bStaging) {
    if (!Continuation) {
        return;
    }
    // One request at a time: the next one is only asked for once this reply is handled.
    Continuation(Token, [this, Self = QPointer<QObject>(this), Key, Generation, Token, bStaging](Result<CollectionBatch> R) {
        auto Carried = std::make_shared<Folded<CollectionBatch>>(Folded<CollectionBatch>{std::move(R), {}});
        if (Carried->Value) {
            Carried->Text = FoldAll(Carried->Value->Tracks);
        }
        PostToGui(Self, [this, Key, Generation, Token, bStaging, Carried] {
            Entry* E = Find(Key);
            if (!E || E->Generation != Generation) {
                return;
            }
            Result<CollectionBatch>& Got = Carried->Value;
            if (!Got) {
                YTM_LOG(LogUI, Warning, "Collection '{}' stopped at {} tracks: {}", S(Key), E->Tracks.size(), Got.error().ToString());
                if (bStaging) {
                    E->bRefreshing = false; // keep the old copy; the next open tries again
                    E->Staging.clear();
                    E->StagingFolded.clear();
                } else {
                    E->bFetching = false;
                    E->FetchError = Q(Got.error().Message);
                    E->ResumeToken = Token;
                }
                emit stateChanged(Key);
                return;
            }
            std::vector<Track>& Into = bStaging ? E->Staging : E->Tracks;
            std::vector<QString>& FoldInto = bStaging ? E->StagingFolded : E->Folded;
            const std::size_t From = Into.size();
            const std::size_t Room = MaxTracksPerCollection - std::min(MaxTracksPerCollection, From);
            const std::size_t Take = std::min(Room, Got->Tracks.size());
            Into.insert(Into.end(), std::make_move_iterator(Got->Tracks.begin()), std::make_move_iterator(Got->Tracks.begin() + static_cast<std::ptrdiff_t>(Take)));
            FoldInto.insert(FoldInto.end(), std::make_move_iterator(Carried->Text.begin()), std::make_move_iterator(Carried->Text.begin() + static_cast<std::ptrdiff_t>(Take)));
            if (!bStaging && Take > 0) {
                emit appended(Key, static_cast<int>(From), static_cast<int>(Take));
                ExtendQueue(Key, From);
            }
            if (Got->ContinuationToken.empty() || Take == 0 || Into.size() >= MaxTracksPerCollection) {
                Finish(*E, Key, bStaging, true);
                return;
            }
            emit stateChanged(Key);
            FetchNext(Key, Generation, Got->ContinuationToken, bStaging);
        });
    });
}

void CollectionStore::Finish(Entry& E, const QString& Key, const bool bStaging, const bool bWhole) {
    E.bFetchedWhole = E.bFetchedWhole || bWhole;
    if (bStaging) {
        ArtworkIdentity::KeepShown(E.Tracks, E.Staging); // the same songs keep the pictures shown (ADR-0213)
        E.Tracks = std::move(E.Staging);
        E.Folded = std::move(E.StagingFolded);
        E.Staging.clear();
        E.StagingFolded.clear();
        emit reset(Key);
        if (Following.Key == Key && Following.Queued < E.Tracks.size()) {
            ExtendQueue(Key, Following.Queued);
        }
    }
    E.bLoadingFirst = E.bFetching = E.bRefreshing = false;
    E.bComplete = true;
    E.FetchError.clear();
    E.ResumeToken.clear();
    // The header covers the whole list now: fill what YTM didn't say.
    if (E.Header.value("trackCount").toInt() <= 0) {
        E.Header.insert("trackCount", static_cast<int>(E.Tracks.size()));
    }
    if (E.Header.value("durationLabel").toString().isEmpty()) {
        E.Header.insert("durationLabel", TotalDuration(E.Tracks));
    }
    if (Following.Key == Key) {
        Following = {}; // nothing more will arrive
    }
    emit stateChanged(Key);
    Evict();
}

// --- Queue ---

void CollectionStore::FollowQueue(const QString& Key, const QueueContext::Kind Type, const std::string& ContextId, const std::size_t QueuedCount) {
    const Entry* E = Find(Key);
    if (!E || E->bComplete) {
        Following = {}; // complete: the queue already has everything
        return;
    }
    Following = {Key, Type, ContextId, QueuedCount};
}

void CollectionStore::ExtendQueue(const QString& Key, const std::size_t From) {
    Entry* E = Find(Key);
    if (!E || Following.Key != Key || !QueueExtend) {
        return;
    }
    const std::size_t Start = std::max(From, Following.Queued);
    if (Start >= E->Tracks.size()) {
        return;
    }
    const std::vector<Track> More(E->Tracks.begin() + static_cast<std::ptrdiff_t>(Start), E->Tracks.end());
    if (!QueueExtend(Following.Type, Following.ContextId, More)) {
        Following = {}; // the user played something else since
        return;
    }
    Following.Queued = E->Tracks.size();
}

} // namespace unsignedhx
