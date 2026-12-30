#include "app/Public/Models/ArtistPageModel.h"

#include <algorithm>
#include <map>

#include <QDateTime>

#include "app/Public/Bridge/BridgeSupport.h"
#include "app/Public/Models/PageFixtures.h"
#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

// --- ArtistPageModel ---

ArtistPageModel::ArtistPageModel(QObject* Parent)
    : VariantListModel({"title", "strapline", "moreBrowseId", "moreBrowseParams", "cards", "tracks", "kind"}, Parent) {
    Loader = [](const QString& Id, std::function<void(Result<Artist>)> Done) {
        Engine* E = AppContext::GetEngine();
        if (!E) {
            Done(MakeError(ErrorCode::InvalidState, "no engine"));
            return;
        }
        E->GetArtist(S(Id), std::move(Done));
    };
    Subscriber = [this](const QString& Id, const bool bSubscribe, std::function<void(Result<void>)> Done) {
        Engine* E = AppContext::GetEngine();
        if (!E) {
            Done(MakeError(ErrorCode::InvalidState, "no engine"));
            return;
        }
        E->SetSubscribed(S(Id), bSubscribe, std::move(Done), S(SubscribeParams)); // the button's params (2.4.5)
    };
    SignedIn = [] {
        Engine* E = AppContext::GetEngine();
        return E && E->IsSignedIn();
    };
    CachedLookup = [](const QString& Id) -> std::optional<CachedArtist> {
        Engine* E = AppContext::GetEngine();
        return E ? E->GetCachedArtist(S(Id)) : std::nullopt;
    };
}

namespace {
    /** An artist page as this session last showed it (ADR-0182). GUI thread only. */
    struct ArtistMemoryEntry {
        Artist Value;
        qint64 FetchedAtMs = 0;
        quint64 Used = 0;
    };

    /** Keyed by identity + channel: a subscribe state is the account's, never another's. */
    std::map<QString, ArtistMemoryEntry>& ArtistMemory() {
        static std::map<QString, ArtistMemoryEntry> Memory;
        return Memory;
    }

    QString ArtistMemoryKey(const QString& ChannelId) {
        Engine* E = AppContext::GetEngine();
        if (!E) {
            return QStringLiteral("none|") + ChannelId;
        }
        const AccountIdentity Who = E->GetIdentity();
        return QStringLiteral("%1|%2|%3|%4").arg(E->IsSignedIn() ? 1 : 0).arg(Who.AuthUser).arg(Q(Who.PageId), ChannelId);
    }
} // namespace

void ArtistPageModel::SetChannelId(const QString& Value) {
    if (ChannelId == Value) {
        return;
    }
    ChannelId = Value;
    emit sourceChanged();
    if (ChannelId.isEmpty()) {
        return;
    }
    // Shown from this session's copy, else the engine's disk copy (ADR-0211), at once;
    // refreshed in the background only when stale.
    qint64 FetchedAtMs = 0;
    if (const auto Kept = ArtistMemory().find(ArtistMemoryKey(ChannelId)); Kept != ArtistMemory().end()) {
        Show(Kept->second.Value);
        Origin = QStringLiteral("memory");
        FetchedAtMs = Kept->second.FetchedAtMs;
    } else if (const std::optional<CachedArtist> Disk = CachedLookup ? CachedLookup(ChannelId) : std::nullopt) {
        Show(Disk->Value);
        Origin = QStringLiteral("disk");
        FetchedAtMs = Disk->SavedAtMs;
    }
    if (FetchedAtMs > 0 && QDateTime::currentMSecsSinceEpoch() - FetchedAtMs < ShelfPageModel::DefaultFreshForMs) {
        return;
    }
    reload();
}

bool ArtistPageModel::HasCached(const QString& Id) {
    if (Id.isEmpty()) {
        return false;
    }
    if (ArtistMemory().contains(ArtistMemoryKey(Id))) {
        return true;
    }
    Engine* E = AppContext::GetEngine();
    return E && E->GetCachedArtist(S(Id)).has_value();
}

void ArtistPageModel::reload() {
    if (ChannelId.isEmpty() || !Loader) {
        return;
    }
    const int ThisLoad = ++Generation;
    const bool bShown = !Header.isEmpty();
    bLoading = !bShown; // a refresh of a shown artist keeps it on screen, no skeleton
    Error.clear();
    emit loadingChanged();
    Loader(ChannelId, [this, Self = QPointer<QObject>(this), ThisLoad, bShown](Result<Artist> R) {
        PostToGui(Self, [this, ThisLoad, bShown, R = std::move(R)] {
            if (ThisLoad != Generation) {
                return;
            }
            bLoading = false;
            if (R) {
                Show(*R);
                Origin = QStringLiteral("network");
                std::map<QString, ArtistMemoryEntry>& Memory = ArtistMemory();
                static quint64 UseClock = 0;
                Memory[ArtistMemoryKey(ChannelId)] = {*R, QDateTime::currentMSecsSinceEpoch(), ++UseClock};
                while (Memory.size() > 12) {
                    Memory.erase(std::min_element(Memory.begin(), Memory.end(), [](const auto& A, const auto& B) { return A.second.Used < B.second.Used; }));
                }
            } else {
                YTM_LOG(LogUI, Warning, "Artist '{}' failed: {}", S(ChannelId), R.error().ToString());
                if (!bShown) {
                    Error = Q(R.error().Message); // a failed refresh keeps the copy that is shown
                }
            }
            emit loadingChanged();
        });
    });
}

void ArtistPageModel::Show(const Artist& Value) {
    const QString ShownThumbnail = Header.value("thumbnail").toString();
    Header = {{"channelId", Q(Value.ChannelId.empty() ? S(ChannelId) : Value.ChannelId)},
              {"name", Q(Value.Name)},
              {"description", Q(Value.Description)},
              {"thumbnail", Q(Value.ThumbnailUrl)},
              {"subscribers", Q(Value.SubscriberCountText)},
              {"monthlyListeners", Q(Value.MonthlyListenersText)},
              {"subscribed", Value.bSubscribed},
              {"shuffleId", Q(Value.ShuffleId)},
              {"radioId", Q(Value.RadioId)}};
    // The same picture under a new URL keeps the one shown (ADR-0213): no reload, no flash.
    if (!ShownThumbnail.isEmpty() && ShelfPageModel::SameArtwork(ShownThumbnail, Header.value("thumbnail").toString())) {
        Header.insert("thumbnail", ShownThumbnail);
    }
    SubscribeParams = Q(Value.SubscribeParams);
    QList<QVariantMap> Shelves;
    for (const Shelf& S : Value.Shelves) {
        if (S.Cards.empty() && S.Tracks.empty()) {
            continue;
        }
        QVariantMap Row = Convert::ToVariant(S);
        const bool bArtists = !S.Cards.empty() && std::ranges::all_of(S.Cards, [](const Card& C) { return C.Kind == ItemKind::Artist; });
        Row.insert("kind", !S.Tracks.empty() ? QStringLiteral("songs") : bArtists ? QStringLiteral("artists") : QStringLiteral("cards"));
        Shelves.push_back(std::move(Row));
    }
    // A refresh moves, adds and removes shelves (ADR-0180); the first show is one reset.
    ShelfPageModel::KeepShownArtwork(Rows, Shelves);
    QStringList Keys = KeysOf(Shelves, &ShelfPageModel::ShelfKey);
    if (Rows.isEmpty()) {
        SetKeyedRows(std::move(Shelves), std::move(Keys));
    } else {
        ApplyKeyedRows(std::move(Shelves), std::move(Keys), 48);
    }
    emit headerChanged();
}

void ArtistPageModel::setSubscribed(const bool bSubscribe) {
    const QString Id = Header.value("channelId").toString();
    if (Id.isEmpty() || Header.value("subscribed").toBool() == bSubscribe || !Subscriber) {
        return;
    }
    if (SignedIn && !SignedIn()) {
        emit toast(tr("Sign in to subscribe to artists."));
        return;
    }
    Header.insert("subscribed", bSubscribe);
    emit headerChanged();
    Subscriber(Id, bSubscribe, [this, Self = QPointer<QObject>(this), bSubscribe, Id](Result<void> R) {
        PostToGui(Self, [this, bSubscribe, Id, bOk = R.has_value(), M = R ? std::string() : R.error().Message] {
            if (bOk || Header.value("channelId").toString() != Id) {
                return;
            }
            Header.insert("subscribed", !bSubscribe); // revert the optimistic change
            emit headerChanged();
            emit toast(tr("Couldn't update the subscription: %1").arg(Q(M)));
        });
    });
}

void ArtistPageModel::PlayMix(const QString& PlaylistId) {
    Engine* E = AppContext::GetEngine();
    if (!E || PlaylistId.isEmpty()) {
        return;
    }
    E->PlayWatchPlaylist(S(PlaylistId), {}, [this, Self = QPointer<QObject>(this)](Result<void> R) {
        if (!R) {
            PostToGui(Self, [this, M = R.error().Message] { emit toast(tr("Couldn't play: %1").arg(Q(M))); });
        }
    });
}

void ArtistPageModel::shuffle() {
    PlayMix(Header.value("shuffleId").toString());
}

void ArtistPageModel::radio() {
    PlayMix(Header.value("radioId").toString());
}

// --- ChartsPageModel ---

ChartsPageModel::ChartsPageModel(QObject* Parent) : ShelfPageModel(Parent) {
    Fetch = [](const QString& Code, std::function<void(Result<ShelfPage>)> Done) {
        Engine* E = AppContext::GetEngine();
        if (!E && PageFixtures::Active()) { // the phone preview and the QML tests (ADR-0300)
            PageFixtures::Browse(QStringLiteral("FEmusic_charts"), Code, {}, false,
                                 [Done](Result<ShelfPage> R, std::optional<Card>) { Done(std::move(R)); });
            return;
        }
        if (!E) {
            Done(MakeError(ErrorCode::InvalidState, "no engine"));
            return;
        }
        if (Code.isEmpty()) {
            E->Browse("FEmusic_charts", std::move(Done));
        } else {
            E->GetCharts(S(Code), std::move(Done));
        }
    };
    SetChartsFetcher(Fetch);
}

void ChartsPageModel::SetChartsFetcher(ChartsFn InFetch) {
    Fetch = std::move(InFetch);
    // The base model's chip slot carries the country code; continuations stay ordinary browses.
    SetLoader([this, Self = QPointer<QObject>(this)](const QString&, const QString& Chip, const QString& Continuation, bool,
                                                     std::function<void(Result<Loaded>)> Done) {
        if (!Continuation.isEmpty()) {
            Engine* E = AppContext::GetEngine();
            if (!E && PageFixtures::Active()) {
                PageFixtures::Browse({}, {}, Continuation, false, [Done](Result<ShelfPage> R, std::optional<Card>) {
                    Done(R ? Result<Loaded>(Loaded{std::move(*R), std::nullopt}) : Result<Loaded>(std::unexpected(R.error())));
                });
                return;
            }
            if (!E) {
                Done(MakeError(ErrorCode::InvalidState, "no engine"));
                return;
            }
            E->BrowseContinuation(S(Continuation), [Done](Result<ShelfPage> R) {
                Done(R ? Result<Loaded>(Loaded{std::move(*R), std::nullopt}) : Result<Loaded>(std::unexpected(R.error())));
            });
            return;
        }
        // The picker options are read in OnPageShown, from the network page or a cached one.
        Fetch(Chip, [Done](Result<ShelfPage> R) {
            if (!R) {
                Done(std::unexpected(R.error()));
                return;
            }
            Done(Loaded{std::move(*R), std::nullopt});
        });
    });
}

void ChartsPageModel::OnPageShown(const ShelfPage& Page) {
    QVariantList Options;
    for (const auto& [Name, Code] : Page.Countries) {
        Options.push_back(QVariantMap{{"name", Q(Name)}, {"code", Q(Code)}});
    }
    Countries = Options;
    if (!Page.Country.empty()) {
        Country = Q(Page.Country);
    }
    emit countryChanged();
}

void ChartsPageModel::componentComplete() {
    if (GetBrowseId().isEmpty()) {
        SetBrowseParams(Country);
        SetBrowseId(QStringLiteral("FEmusic_charts"));
    }
}

void ChartsPageModel::SetCountry(const QString& Value) {
    const QString Code = Value.trimmed().toUpper();
    if (Code == Country || (!Code.isEmpty() && (Code.size() != 2 || Code[0] < u'A' || Code[0] > u'Z' || Code[1] < u'A' || Code[1] > u'Z'))) {
        return;
    }
    Country = Code;
    emit countryChanged();
    if (!GetBrowseId().isEmpty()) {
        SetBrowseParams(Country); // reloads
    }
}

QString ChartsPageModel::GetCountryName() const {
    for (const QVariant& Option : Countries) {
        const QVariantMap M = Option.toMap();
        if (M.value("code").toString() == Country) {
            return M.value("name").toString();
        }
    }
    return Country == QStringLiteral("ZZ") ? tr("Global") : Country;
}

} // namespace unsignedhx
