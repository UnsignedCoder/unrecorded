#include "app/Public/Models/ArtistPageModel.h"

#include <algorithm>

#include "app/Public/Bridge/BridgeSupport.h"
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
}

void ArtistPageModel::SetChannelId(const QString& Value) {
    if (ChannelId == Value) {
        return;
    }
    ChannelId = Value;
    emit sourceChanged();
    reload();
}

void ArtistPageModel::reload() {
    if (ChannelId.isEmpty() || !Loader) {
        return;
    }
    const int ThisLoad = ++Generation;
    bLoading = true;
    Error.clear();
    emit loadingChanged();
    Loader(ChannelId, [this, Self = QPointer<QObject>(this), ThisLoad](Result<Artist> R) {
        PostToGui(Self, [this, ThisLoad, R = std::move(R)] {
            if (ThisLoad != Generation) {
                return;
            }
            bLoading = false;
            if (R) {
                Show(*R);
            } else {
                YTM_LOG(LogUI, Warning, "Artist '{}' failed: {}", S(ChannelId), R.error().ToString());
                Error = Q(R.error().Message);
            }
            emit loadingChanged();
        });
    });
}

void ArtistPageModel::Show(const Artist& Value) {
    Header = {{"channelId", Q(Value.ChannelId.empty() ? S(ChannelId) : Value.ChannelId)},
              {"name", Q(Value.Name)},
              {"description", Q(Value.Description)},
              {"thumbnail", Q(Value.ThumbnailUrl)},
              {"subscribers", Q(Value.SubscriberCountText)},
              {"monthlyListeners", Q(Value.MonthlyListenersText)},
              {"subscribed", Value.bSubscribed},
              {"shuffleId", Q(Value.ShuffleId)},
              {"radioId", Q(Value.RadioId)}};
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
    SetRows(std::move(Shelves));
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
            if (!E) {
                Done(MakeError(ErrorCode::InvalidState, "no engine"));
                return;
            }
            E->BrowseContinuation(S(Continuation), [Done](Result<ShelfPage> R) {
                Done(R ? Result<Loaded>(Loaded{std::move(*R), std::nullopt}) : Result<Loaded>(std::unexpected(R.error())));
            });
            return;
        }
        Fetch(Chip, [this, Self, Done](Result<ShelfPage> R) {
            if (!R) {
                Done(std::unexpected(R.error()));
                return;
            }
            QVariantList Options;
            for (const auto& [Name, Code] : R->Countries) {
                Options.push_back(QVariantMap{{"name", Q(Name)}, {"code", Q(Code)}});
            }
            PostToGui(Self, [this, Options, Selected = Q(R->Country)] {
                Countries = Options;
                if (!Selected.isEmpty()) {
                    Country = Selected;
                }
                emit countryChanged();
            });
            Done(Loaded{std::move(*R), std::nullopt});
        });
    });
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
