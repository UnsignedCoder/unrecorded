#include "app/Public/Bridge/PlayerBridge.h"

#include <QQmlEngine>

#include "app/Public/Bridge/BridgeSupport.h"

namespace unsignedhx {

PlayerBridge::PlayerBridge(Engine* InEngine, QObject* Parent) : QObject(Parent), EngineRef(InEngine) {
    PositionTimer.setInterval(250);
    connect(&PositionTimer, &QTimer::timeout, this, &PlayerBridge::Poll);
    if (!EngineRef) {
        return;
    }
    Apply(EngineRef->Playback().GetSnapshot());
    Subscriptions.push_back(EngineRef->Events().Subscribe<Events::PlaybackChanged>([this, Self = QPointer<QObject>(this)](const Events::PlaybackChanged& E) {
        PostToGui(Self, [this, S = E.Snapshot] { Apply(S); });
    }));
}

PlayerBridge* PlayerBridge::create(QQmlEngine*, QJSEngine*) {
    auto* Bridge = new PlayerBridge(AppContext::GetEngine());
    QQmlEngine::setObjectOwnership(Bridge, QQmlEngine::JavaScriptOwnership);
    return Bridge;
}

void PlayerBridge::Apply(const PlaybackSnapshot& NewSnapshot) {
    const std::uint64_t NewItem = NewSnapshot.Current ? NewSnapshot.Current->ItemId : 0;
    const bool bTrackChanged = NewItem != CurrentItemId || NewSnapshot.Current.has_value() != Snapshot.Current.has_value();
    const bool bPositionChanged = NewSnapshot.Position != Snapshot.Position;
    const bool bNewError = !NewSnapshot.LastError.empty()
                           && (NewSnapshot.LastError != Snapshot.LastError || NewSnapshot.LastErrorVideoId != Snapshot.LastErrorVideoId);
    // Region-unavailable tracks: skipped ones never surface as LastError (the next track clears it).
    QStringList NewlyUnavailable;
    for (const std::string& Id : NewSnapshot.UnavailableVideoIds) {
        const QString QId = Q(Id);
        if (!Unavailable.contains(QId)) {
            Unavailable.insert(QId);
            NewlyUnavailable.push_back(QId);
        }
    }
    Snapshot = NewSnapshot;
    if (bTrackChanged) {
        CurrentItemId = NewItem;
        TrackMap = Snapshot.Current ? Convert::ToVariant(Snapshot.Current->Song) : QVariantMap{};
        emit trackChanged();
    }
    emit changed();
    if (!NewlyUnavailable.isEmpty()) {
        ++UnavailableRevision;
        emit unavailableChanged();
    }
    if (bNewError && Snapshot.LastErrorCode == ErrorCode::WebViewOutdated) {
        emit webViewOutdated(Q(Snapshot.LastError));
    } else if (bNewError) {
        const bool bRegion = Snapshot.LastErrorCode == ErrorCode::Unplayable || Snapshot.LastErrorCode == ErrorCode::RegionRestricted;
        emit playbackError(bRegion ? tr("Not available in your region: %1").arg(Q(Snapshot.LastError)) : Q(Snapshot.LastError), bRegion);
    } else if (!NewlyUnavailable.isEmpty()) {
        emit playbackError(tr("Skipped %n song(s) that aren't available in your region", nullptr, static_cast<int>(NewlyUnavailable.size())), true);
    }
    if (bPositionChanged) {
        emit positionChanged();
    }
    // Smooth position only while it moves.
    if (Snapshot.State == PlayerState::Playing && EngineRef) {
        if (!PositionTimer.isActive()) {
            PositionTimer.start();
        }
    } else {
        PositionTimer.stop();
    }
}

void PlayerBridge::Poll() {
    if (!EngineRef) {
        return;
    }
    Apply(EngineRef->Playback().GetSnapshot());
}

QString PlayerBridge::GetState() const {
    return Convert::StateName(Snapshot.State);
}

bool PlayerBridge::IsPlaying() const {
    return Snapshot.State == PlayerState::Playing || Snapshot.State == PlayerState::Buffering || Snapshot.State == PlayerState::Loading;
}

QString PlayerBridge::GetSource() const {
    return Q(Snapshot.Source);
}

QString PlayerBridge::GetLastError() const {
    return Q(Snapshot.LastError);
}

void PlayerBridge::togglePause() {
    if (EngineRef) {
        EngineRef->Playback().TogglePause();
    }
}

void PlayerBridge::next() {
    if (EngineRef) {
        EngineRef->Playback().Next();
    }
}

void PlayerBridge::previous() {
    if (EngineRef) {
        EngineRef->Playback().Previous();
    }
}

void PlayerBridge::seek(const qint64 PositionMs) {
    if (EngineRef) {
        EngineRef->Playback().Seek(std::chrono::milliseconds{std::max<qint64>(0, PositionMs)});
    }
}

void PlayerBridge::stop() {
    if (EngineRef) {
        EngineRef->Playback().Stop();
    }
}

void PlayerBridge::setVolume(const double Linear) {
    const double Clamped = std::clamp(Linear, 0.0, 1.0);
    if (Clamped == Volume) {
        return;
    }
    Volume = Clamped;
    if (EngineRef) {
        EngineRef->Playback().SetVolume(static_cast<float>(Volume));
    }
    emit volumeChanged();
}

} // namespace unsignedhx
