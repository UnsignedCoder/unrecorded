#pragma once
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include "engine/Public/Core/EventBus.h"
#include "engine/Public/Playback/PlaybackController.h"

class QQmlEngine;
class QJSEngine;

namespace unsignedhx {
    class Engine;

    /**
     * @brief Now playing + transport controls for QML (player bar, Now Playing, mini player).
     *
     * State comes from `Events::PlaybackChanged` (queued to the GUI thread). While playing, a
     * 250 ms GUI timer also reads the controller's snapshot (a cheap, locked copy), so the seek
     * bar moves smoothly between the engine's ~1 Hz events.
     *
     * @see PlaybackController, docs/ui/QT_UI.md
     */
    class PlayerBridge : public QObject {
        Q_OBJECT
        QML_ELEMENT
        QML_SINGLETON

        /** "idle", "loading", "buffering", "playing", "paused", "ended", "error". */
        Q_PROPERTY(QString state READ GetState NOTIFY changed)
        /** True while playing or buffering (the play/pause icon). */
        Q_PROPERTY(bool playing READ IsPlaying NOTIFY changed)
        /** A track is loaded. */
        Q_PROPERTY(bool hasTrack READ HasTrack NOTIFY trackChanged)
        /** The current track as a map (same keys as the models' tracks). */
        Q_PROPERTY(QVariantMap track READ GetTrack NOTIFY trackChanged)
        /** Position and length in milliseconds. */
        Q_PROPERTY(qint64 position READ GetPosition NOTIFY positionChanged)
        Q_PROPERTY(qint64 duration READ GetDuration NOTIFY changed)
        /** "native", "fallback" or "cache". */
        Q_PROPERTY(QString source READ GetSource NOTIFY changed)
        /** YouTube is playing an ad (fallback, free accounts). */
        Q_PROPERTY(bool ad READ IsAd NOTIFY changed)
        /** Last load error ("Song X: not available"), empty if none. */
        Q_PROPERTY(QString lastError READ GetLastError NOTIFY changed)
        /** 0..1. */
        Q_PROPERTY(double volume READ GetVolume WRITE setVolume NOTIFY volumeChanged)

    public:
        explicit PlayerBridge(Engine* InEngine, QObject* Parent = nullptr);
        static PlayerBridge* create(QQmlEngine* QmlEngine, QJSEngine* JsEngine);

        QString GetState() const;
        bool IsPlaying() const;
        bool HasTrack() const { return Snapshot.Current.has_value(); }
        QVariantMap GetTrack() const { return TrackMap; }
        qint64 GetPosition() const { return Snapshot.Position.count(); }
        qint64 GetDuration() const { return Snapshot.Duration.count(); }
        QString GetSource() const;
        bool IsAd() const { return Snapshot.bAd; }
        QString GetLastError() const;
        double GetVolume() const { return Volume; }

        Q_INVOKABLE void togglePause();
        Q_INVOKABLE void next();
        Q_INVOKABLE void previous();
        Q_INVOKABLE void seek(qint64 PositionMs);
        Q_INVOKABLE void stop();
        Q_INVOKABLE void setVolume(double Linear);

        /** @brief Applies a snapshot (GUI thread). Public so tests can drive the bridge without an engine. */
        void Apply(const PlaybackSnapshot& NewSnapshot);

    signals:
        void changed();
        void trackChanged();
        void positionChanged();
        void volumeChanged();

    private:
        void Poll();

        Engine* EngineRef = nullptr;
        PlaybackSnapshot Snapshot;
        QVariantMap TrackMap;
        std::uint64_t CurrentItemId = 0;
        double Volume = 1.0;
        QTimer PositionTimer;
        std::vector<EventSubscription> Subscriptions;
    };
} // namespace unsignedhx
