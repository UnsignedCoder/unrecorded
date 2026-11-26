#include "app/Public/Bridge/EngineBridge.h"

#include <QQmlEngine>

#include "app/Public/Bridge/Artwork.h"
#include "app/Public/Bridge/BridgeSupport.h"
#include "engine/Public/Auth/WebView2Runtime.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/Version.h"

namespace unsignedhx {

EngineBridge::EngineBridge(Engine* InEngine, QObject* Parent) : QObject(Parent), EngineRef(InEngine) {
    if (!EngineRef) {
        return;
    }
    // Initial state (events may have fired before we subscribed).
    bSignedIn = EngineRef->IsSignedIn();
    if (const auto Account = EngineRef->GetAccount()) {
        AccountName = Q(Account->Name);
        AccountHandle = Q(Account->Handle);
        AccountPhoto = Q(Account->PhotoUrl);
        bPremium = Account->bIsPremium;
    }
    const BackendDecision Decision = EngineRef->GetBackendDecision();
    Backend = Decision.Choice == BackendChoice::Native ? QStringLiteral("native") : QStringLiteral("fallback");
    BackendReason = Q(Decision.Reason);
    bShowFallbackBanner = Decision.bShowBanner;

    EventBus& Bus = EngineRef->Events();
    Subscriptions.push_back(Bus.Subscribe<Events::AccountChanged>([this, Self = QPointer<QObject>(this)](const Events::AccountChanged& E) {
        PostToGui(Self, [this, E] {
            bSignedIn = E.bSignedIn;
            AccountName = Q(E.Account.Name);
            AccountHandle = Q(E.Account.Handle);
            AccountPhoto = Q(E.Account.PhotoUrl);
            bPremium = E.Account.bIsPremium;
            emit accountChanged();
        });
    }));
    Subscriptions.push_back(Bus.Subscribe<Events::BackendChanged>([this, Self = QPointer<QObject>(this)](const Events::BackendChanged& E) {
        PostToGui(Self, [this, E] {
            Backend = E.Decision.Choice == BackendChoice::Native ? QStringLiteral("native") : QStringLiteral("fallback");
            BackendReason = Q(E.Decision.Reason);
            bShowFallbackBanner = E.Decision.bShowBanner;
            emit backendChanged();
        });
    }));
    Subscriptions.push_back(Bus.Subscribe<Events::NetworkChanged>([this, Self = QPointer<QObject>(this)](const Events::NetworkChanged& E) {
        PostToGui(Self, [this, bNow = E.bOnline] {
            if (bOnline != bNow) {
                bOnline = bNow;
                emit onlineChanged();
            }
        });
    }));
    Subscriptions.push_back(Bus.Subscribe<Events::LibraryUpdated>([this, Self = QPointer<QObject>(this)](const Events::LibraryUpdated&) {
        PostToGui(Self, [this] {
            ++LibraryRevision;
            emit libraryChanged();
        });
    }));
    Subscriptions.push_back(Bus.Subscribe<Events::LibrarySyncProgress>([this, Self = QPointer<QObject>(this)](const Events::LibrarySyncProgress& E) {
        PostToGui(Self, [this, E] {
            bSyncing = !E.bFinished;
            SyncStatus = E.bFinished ? QString() : QStringLiteral("Syncing %1 %2/%3").arg(Q(E.Stage)).arg(E.Done).arg(E.Total);
            emit syncChanged();
            if (E.bFinished && !E.Error.empty()) {
                emit toast(QStringLiteral("Library sync failed: %1").arg(Q(E.Error)));
            }
        });
    }));
}

EngineBridge::~EngineBridge() = default;

EngineBridge* EngineBridge::create(QQmlEngine* QmlEngine, QJSEngine*) {
    auto* Bridge = new EngineBridge(AppContext::GetEngine());
    QQmlEngine::setObjectOwnership(Bridge, QQmlEngine::JavaScriptOwnership);
    (void)QmlEngine;
    return Bridge;
}

QString EngineBridge::GetEngineVersion() const {
    return QString::fromUtf8(EngineVersion);
}

int EngineBridge::GetApiVersion() const {
    return EngineApiVersion;
}

QString EngineBridge::GetLogsDirectory() const {
    return QString::fromStdWString(Paths::GetLogsDir().wstring());
}

void EngineBridge::signIn() {
    if (!EngineRef) {
        return;
    }
    EngineRef->SignIn([this, Self = QPointer<QObject>(this)](Result<AccountInfo> R) {
        PostToGui(Self, [this, bOk = R.has_value(), Code = R ? ErrorCode::None : R.error().Code, Message = R ? R->Name : R.error().Message] {
            if (bOk) {
                emit signInFinished(true, Q(Message));
            } else {
                ReportSignInFailure(Code, Q(Message));
            }
        });
    });
}

void EngineBridge::signOut() {
    if (!EngineRef) {
        return;
    }
    EngineRef->SignOut([this, Self = QPointer<QObject>(this)](Result<void> R) {
        if (!R) {
            PostToGui(Self, [this, M = R.error().Message] { emit toast(QStringLiteral("Sign-out failed: %1").arg(Q(M))); });
        }
    });
}

void EngineBridge::syncLibrary() {
    if (!EngineRef || bSyncing) {
        return;
    }
    bSyncing = true;
    SyncStatus = QStringLiteral("Syncing…");
    emit syncChanged();
    EngineRef->SyncLibrary({});
}

QVariantList EngineBridge::searchLibrary(const QString& Query, const QString& PlaylistId) const {
    QVariantList Out;
    if (!EngineRef) {
        return Out;
    }
    for (const LibraryHit& Hit : EngineRef->SearchLibrary(S(Query), S(PlaylistId))) {
        QVariantMap Row = Convert::ToVariant(Hit.Song);
        Row.insert("playlistId", Q(Hit.PlaylistId));
        Row.insert("score", Hit.Score);
        Out.push_back(Row);
    }
    return Out;
}

void EngineBridge::playTracks(const QVariantList& Tracks, const int Index, const QString& ContextTitle) {
    if (!EngineRef || Tracks.isEmpty()) {
        return;
    }
    std::vector<Track> List;
    List.reserve(static_cast<std::size_t>(Tracks.size()));
    for (const QVariant& T : Tracks) {
        List.push_back(Convert::TrackFromVariant(T.toMap()));
    }
    QueueContext Context;
    Context.Title = S(ContextTitle);
    EngineRef->PlayTracks(List, static_cast<std::size_t>(std::clamp<int>(Index, 0, static_cast<int>(List.size()) - 1)), std::move(Context));
}

void EngineBridge::playRadio(const QString& VideoId) {
    if (!EngineRef) {
        return;
    }
    EngineRef->PlayRadio(S(VideoId), [this, Self = QPointer<QObject>(this)](Result<void> R) {
        if (!R) {
            PostToGui(Self, [this, M = R.error().Message] { emit toast(QStringLiteral("Couldn't start radio: %1").arg(Q(M))); });
        }
    });
}

void EngineBridge::rateTrack(const QString& VideoId, const QString& Rating) {
    if (!EngineRef) {
        return;
    }
    const LikeStatus Status = Rating == QStringLiteral("like") ? LikeStatus::Like : Rating == QStringLiteral("dislike") ? LikeStatus::Dislike : LikeStatus::Indifferent;
    EngineRef->RateTrack(S(VideoId), Status, [this, Self = QPointer<QObject>(this)](Result<void> R) {
        if (!R) {
            PostToGui(Self, [this, M = R.error().Message] { emit toast(QStringLiteral("Couldn't update the rating: %1").arg(Q(M))); });
        }
    });
}

QString EngineBridge::GetWebViewMinimumVersion() const {
    return QString::fromStdWString(std::wstring(WebView2Runtime::MinimumVersion));
}

void EngineBridge::ReportSignInFailure(const ErrorCode Code, const QString& Message) {
    if (Code == ErrorCode::WebViewOutdated) {
        emit webViewOutdated(GetWebViewMinimumVersion(), Message);
        return;
    }
    if (Code == ErrorCode::Cancelled) {
        return; // the user closed the window: not an error worth a toast
    }
    emit signInFinished(false, Message);
}

QString EngineBridge::artUrl(const QString& Url, const int SizePx) const {
    return ThumbnailImageProvider::SourceFor(Url, SizePx);
}

bool EngineBridge::isPlayable(const QString& VideoId) const {
    return !EngineRef || EngineRef->Playback().IsPlayable(S(VideoId));
}

} // namespace unsignedhx
