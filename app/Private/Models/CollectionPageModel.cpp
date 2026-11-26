#include "app/Public/Models/CollectionPageModel.h"

#include <algorithm>
#include <random>

#include "app/Public/Bridge/BridgeSupport.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Library/LibraryCache.h"

namespace unsignedhx {

namespace {
    QStringList CollectionRoleKeys() {
        QStringList Keys = {"videoId",  "title",     "artists",    "artistsText", "albumId",   "albumName", "duration",    "durationLabel",
                            "explicit", "thumbnail", "setVideoId", "like",        "available", "playable",  "sourceIndex", "downloaded"};
        return Keys;
    }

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
} // namespace

CollectionPageModel::CollectionPageModel(QObject* Parent)
    : VariantListModel(CollectionRoleKeys(), Parent), Loader(DefaultLoader()) {
    Engine* E = AppContext::GetEngine();
    SignedIn = [] {
        Engine* Now = AppContext::GetEngine();
        return Now && Now->IsSignedIn();
    };
    if (!E) {
        return;
    }
    LocalSearch = [](const QString& Query, const QString& PlaylistId) -> std::optional<std::vector<LibraryHit>> {
        Engine* Now = AppContext::GetEngine();
        if (!Now || !Now->GetLibrary()->FindPlaylist(S(PlaylistId))) {
            return std::nullopt;
        }
        return Now->SearchLibrary(S(Query), S(PlaylistId), 5000);
    };
    Mutator = [](const QString& PlaylistId, std::vector<PlaylistEdit> Edits, std::function<void(Result<void>)> Done) {
        Engine* Now = AppContext::GetEngine();
        if (!Now) {
            Done(MakeError(ErrorCode::InvalidState, "no engine"));
            return;
        }
        Now->EditPlaylist(S(PlaylistId), Edits, std::move(Done));
    };
    Downloads.Download = [](const std::vector<std::string>& Ids) {
        if (Engine* Now = AppContext::GetEngine()) { Now->DownloadTracks(Ids); }
    };
    Downloads.Remove = [](const std::vector<std::string>& Ids) {
        if (Engine* Now = AppContext::GetEngine()) { Now->RemoveDownloads(Ids, {}); }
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
            RefreshDownloads();
            if (P.bFinished && P.Failed > 0) {
                emit toast(tr("%1 of %2 downloads failed: %3").arg(P.Failed).arg(P.Total).arg(Q(P.Error)));
            }
        });
    }));
    // A sync can change the library copy the filter searches.
    Subscriptions.push_back(E->Events().Subscribe<Events::LibraryUpdated>([this, Self = QPointer<QObject>(this)](const Events::LibraryUpdated&) {
        PostToGui(Self, [this] {
            if (!Filter.isEmpty()) {
                Rebuild();
            }
        });
    }));
}

void CollectionPageModel::SetKind(const QString& Value) {
    if (Kind == Value) {
        return;
    }
    Kind = Value;
    emit sourceChanged();
    reload();
}

void CollectionPageModel::SetSourceId(const QString& Value) {
    if (SourceId == Value) {
        return;
    }
    SourceId = Value;
    emit sourceChanged();
    reload();
}

CollectionPageModel::LoaderFn CollectionPageModel::DefaultLoader() {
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
                QVariantMap H{{"kind", QStringLiteral("album")},
                              {"title", Q(R->Title)},
                              {"typeLabel", R->Type.empty() ? QStringLiteral("Album") : Q(R->Type)},
                              {"artists", Convert::ToVariant(R->Artists)},
                              {"artistsText", Convert::ArtistsText(R->Artists)},
                              {"owner", Convert::ArtistsText(R->Artists)},
                              {"ownerId", R->Artists.empty() ? QString() : Q(R->Artists.front().Id)},
                              {"year", Q(R->Year)},
                              {"trackCount", R->TrackCount > 0 ? R->TrackCount : static_cast<int>(R->Tracks.size())},
                              {"durationLabel", R->DurationLabel.empty() ? TotalDuration(R->Tracks) : Q(R->DurationLabel)},
                              {"description", Q(R->Description)},
                              {"thumbnail", Q(R->ThumbnailUrl)},
                              {"playlistId", Q(R->AudioPlaylistId)},
                              {"explicit", R->bExplicit},
                              {"owned", false},
                              {"moreShelves", ShelvesOf(R->MoreShelves)}};
                Done(Loaded{std::move(H), std::move(R->Tracks)});
            });
            return;
        }
        const std::string PlaylistId = InKind == QStringLiteral("liked") ? std::string("LM") : S(Id);
        E->GetPlaylist(PlaylistId, [Done, bLiked = InKind == QStringLiteral("liked")](Result<Playlist> R) {
            if (!R) {
                Done(std::unexpected(R.error()));
                return;
            }
            QVariantMap H{{"kind", QStringLiteral("playlist")},
                          {"title", bLiked ? QStringLiteral("Liked music") : Q(R->Title)},
                          {"typeLabel", QStringLiteral("Playlist")},
                          {"owner", Q(R->Author)},
                          {"ownerId", Q(R->AuthorId)},
                          {"year", Q(R->Year)},
                          {"trackCount", R->TrackCount > 0 ? R->TrackCount : static_cast<int>(R->Tracks.size())},
                          {"durationLabel", R->DurationLabel.empty() ? TotalDuration(R->Tracks) : Q(R->DurationLabel)},
                          {"description", Q(R->Description)},
                          {"thumbnail", Q(R->ThumbnailUrl)},
                          {"playlistId", Q(R->Id)},
                          {"privacy", Q(R->Privacy)},
                          {"explicit", false},
                          {"owned", R->bOwned && !bLiked}, // liked songs aren't renamed or reordered
                          {"moreShelves", QVariantList{}}};
            Done(Loaded{std::move(H), std::move(R->Tracks)});
        });
    };
}

void CollectionPageModel::reload() {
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
                Show(std::move(R->Header), std::move(R->Tracks));
            } else {
                YTM_LOG(LogUI, Warning, "Collection '{}' failed: {}", S(SourceId), R.error().ToString());
                Error = Q(R.error().Message);
            }
            emit loadingChanged();
        });
    });
}

void CollectionPageModel::Show(QVariantMap InHeader, std::vector<Track> InTracks) {
    Header = std::move(InHeader);
    Tracks = std::move(InTracks);
    Rebuild();
    RefreshDownloads();
    emit headerChanged();
}

bool CollectionPageModel::IsEditable() const {
    return Header.value("owned").toBool() && (!SignedIn || SignedIn());
}

// --- Filter ---

QString CollectionPageModel::Fold(const QString& Text) {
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

std::vector<int> CollectionPageModel::FilterTracks(const std::vector<Track>& InTracks, const QString& Query) {
    const QStringList Tokens = Fold(Query).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    std::vector<int> Out;
    for (int I = 0; I < static_cast<int>(InTracks.size()); ++I) {
        const Track& T = InTracks[static_cast<std::size_t>(I)];
        const QString Haystack = Fold(Q(T.Title) + QLatin1Char(' ') + Convert::ArtistsText(T.Artists) + QLatin1Char(' ') + Q(T.Album.Name));
        if (std::ranges::all_of(Tokens, [&](const QString& Token) { return Haystack.contains(Token); })) {
            Out.push_back(I);
        }
    }
    return Out;
}

void CollectionPageModel::SetFilter(const QString& Value) {
    if (Filter == Value) {
        return;
    }
    Filter = Value;
    Rebuild();
}

void CollectionPageModel::Rebuild() {
    std::vector<int> Visible;
    const QString Query = Filter.trimmed();
    QString Source;
    if (Query.isEmpty()) {
        Visible.resize(Tracks.size());
        for (int I = 0; I < static_cast<int>(Tracks.size()); ++I) {
            Visible[static_cast<std::size_t>(I)] = I;
        }
    } else {
        const QString PlaylistId = Kind == QStringLiteral("liked") ? QStringLiteral("LM") : Header.value("playlistId").toString();
        std::optional<std::vector<LibraryHit>> Hits;
        if (Kind != QStringLiteral("album") && LocalSearch && !PlaylistId.isEmpty()) {
            Hits = LocalSearch(Query, PlaylistId);
        }
        if (Hits) {
            // Map hits from the synced copy onto this page's list (positions can drift after edits).
            Source = QStringLiteral("library");
            for (const LibraryHit& Hit : *Hits) {
                int At = -1;
                if (Hit.Position >= 0 && Hit.Position < static_cast<int>(Tracks.size()) && Tracks[static_cast<std::size_t>(Hit.Position)].VideoId == Hit.Song.VideoId) {
                    At = Hit.Position;
                } else {
                    const auto It = std::ranges::find_if(Tracks, [&](const Track& T) { return T.VideoId == Hit.Song.VideoId; });
                    At = It == Tracks.end() ? -1 : static_cast<int>(It - Tracks.begin());
                }
                if (At >= 0 && std::ranges::find(Visible, At) == Visible.end()) {
                    Visible.push_back(At);
                }
            }
            std::ranges::sort(Visible); // playlist order
        } else {
            Source = QStringLiteral("page");
            Visible = FilterTracks(Tracks, Query);
        }
    }
    Engine* E = AppContext::GetEngine();
    QList<QVariantMap> NewRows;
    NewRows.reserve(static_cast<qsizetype>(Visible.size()));
    for (const int I : Visible) {
        const Track& T = Tracks[static_cast<std::size_t>(I)];
        QVariantMap Row = Convert::ToVariant(T);
        Row.insert("playable", T.bIsAvailable && (!E || E->Playback().IsPlayable(T.VideoId)));
        Row.insert("sourceIndex", I);
        Row.insert("downloaded", Downloads.IsDownloaded && Downloads.IsDownloaded(T.VideoId));
        NewRows.push_back(std::move(Row));
    }
    SetRows(std::move(NewRows));
    FilterSource = Source;
    emit filterChanged();
}

// --- Playback ---

void CollectionPageModel::PlayFrom(const int Index) {
    Engine* E = AppContext::GetEngine();
    if (!E || Tracks.empty()) {
        return;
    }
    QueueContext Context;
    Context.Type = Kind == QStringLiteral("album") ? QueueContext::Kind::Album : QueueContext::Kind::Playlist;
    Context.Id = S(Header.value("playlistId").toString());
    Context.Title = S(Header.value("title").toString());
    E->PlayTracks(Tracks, static_cast<std::size_t>(std::clamp<int>(Index, 0, static_cast<int>(Tracks.size()) - 1)), std::move(Context));
}

void CollectionPageModel::playAt(const int Row) {
    if (Row < 0 || Row >= Rows.size()) {
        return;
    }
    PlayFrom(Rows[Row].value("sourceIndex").toInt());
}

void CollectionPageModel::shuffleAll() {
    Engine* E = AppContext::GetEngine();
    if (!E || Tracks.empty()) {
        return;
    }
    std::mt19937 Random{std::random_device{}()};
    PlayFrom(std::uniform_int_distribution<int>(0, static_cast<int>(Tracks.size()) - 1)(Random));
    E->Queue().SetShuffle(true);
}

void CollectionPageModel::startRadio() {
    Engine* E = AppContext::GetEngine();
    const QString PlaylistId = Kind == QStringLiteral("liked") ? QStringLiteral("LM") : Header.value("playlistId").toString();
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
    for (const Track& T : Tracks) {
        Count += Downloads.IsDownloaded && Downloads.IsDownloaded(T.VideoId) ? 1 : 0;
        bAnyPending = bAnyPending || (Downloads.IsPending && Downloads.IsPending(T.VideoId));
    }
    for (int I = 0; I < Rows.size(); ++I) {
        const bool bNow = Downloads.IsDownloaded && Downloads.IsDownloaded(S(Rows[I].value("videoId").toString()));
        if (Rows[I].value("downloaded").toBool() != bNow) {
            QVariantMap Row = Rows[I];
            Row.insert("downloaded", bNow);
            SetRow(I, std::move(Row));
        }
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
    std::vector<std::string> Ids;
    for (const Track& T : Tracks) {
        if (T.bIsAvailable && !T.VideoId.empty() && !(Downloads.IsDownloaded && Downloads.IsDownloaded(T.VideoId))) {
            Ids.push_back(T.VideoId);
        }
    }
    if (Ids.empty()) {
        return;
    }
    Downloads.Download(Ids);
    RefreshDownloads();
    emit toast(tr("Downloading %n track(s)", nullptr, static_cast<int>(Ids.size())));
}

void CollectionPageModel::removeDownload() {
    if (!Downloads.Remove) {
        return;
    }
    std::vector<std::string> Ids;
    for (const Track& T : Tracks) {
        Ids.push_back(T.VideoId);
    }
    Downloads.Remove(Ids);
    // The unpin runs on an engine worker; refresh once it has had time to land.
    QMetaObject::invokeMethod(this, [this] { RefreshDownloads(); }, Qt::QueuedConnection);
}

// --- Owner edits ---

void CollectionPageModel::SendEdits(std::vector<PlaylistEdit> Edits, const QString& What) {
    const QString PlaylistId = Header.value("playlistId").toString();
    if (!Mutator || PlaylistId.isEmpty()) {
        return;
    }
    Mutator(PlaylistId, std::move(Edits), [this, Self = QPointer<QObject>(this), What](Result<void> R) {
        PostToGui(Self, [this, What, bOk = R.has_value(), M = R ? std::string() : R.error().Message] {
            if (!bOk) {
                emit toast(tr("Couldn't %1: %2").arg(What, Q(M)));
                reload(); // drop the optimistic change
            }
        });
    });
}

void CollectionPageModel::rename(const QString& Title) {
    const QString Clean = Title.trimmed().left(150);
    if (!IsEditable() || Clean.isEmpty() || Clean == Header.value("title").toString()) {
        return;
    }
    Header.insert("title", Clean);
    emit headerChanged();
    SendEdits({PlaylistEdit{.Action = PlaylistEdit::Kind::Rename, .Value = S(Clean)}}, tr("rename the playlist"));
}

void CollectionPageModel::setPrivacy(const QString& Privacy) {
    if (!IsEditable() || (Privacy != QStringLiteral("PUBLIC") && Privacy != QStringLiteral("UNLISTED") && Privacy != QStringLiteral("PRIVATE")) ||
        Privacy == Header.value("privacy").toString()) {
        return;
    }
    Header.insert("privacy", Privacy);
    emit headerChanged();
    SendEdits({PlaylistEdit{.Action = PlaylistEdit::Kind::SetPrivacy, .Value = S(Privacy)}}, tr("change who can see the playlist"));
}

void CollectionPageModel::removeAt(const int Row) {
    if (!IsEditable() || Row < 0 || Row >= Rows.size()) {
        return;
    }
    const int Index = Rows[Row].value("sourceIndex").toInt();
    const Track Removed = Tracks[static_cast<std::size_t>(Index)];
    if (Removed.SetVideoId.empty()) {
        emit toast(tr("This track can't be removed here."));
        return;
    }
    Tracks.erase(Tracks.begin() + Index);
    Header.insert("trackCount", std::max(0, Header.value("trackCount").toInt() - 1));
    Rebuild();
    RefreshDownloads();
    emit headerChanged();
    SendEdits({PlaylistEdit{.Action = PlaylistEdit::Kind::RemoveVideo, .VideoId = Removed.VideoId, .SetVideoId = Removed.SetVideoId}}, tr("remove the track"));
}

void CollectionPageModel::move(const int From, const int To) {
    if (!IsEditable() || !Filter.trimmed().isEmpty() || From == To || From < 0 || To < 0 || From >= static_cast<int>(Tracks.size()) ||
        To >= static_cast<int>(Tracks.size())) {
        return;
    }
    const Track Moved = Tracks[static_cast<std::size_t>(From)];
    if (Moved.SetVideoId.empty()) {
        return;
    }
    Tracks.erase(Tracks.begin() + From);
    Tracks.insert(Tracks.begin() + To, Moved);
    // YTM moves "before" an entry: the one now after the moved track (none = to the end).
    const std::string Before = To + 1 < static_cast<int>(Tracks.size()) ? Tracks[static_cast<std::size_t>(To + 1)].SetVideoId : std::string();
    Rebuild();
    SendEdits({PlaylistEdit{.Action = PlaylistEdit::Kind::MoveBefore, .SetVideoId = Moved.SetVideoId, .BeforeSetVideoId = Before}}, tr("move the track"));
}

} // namespace unsignedhx
