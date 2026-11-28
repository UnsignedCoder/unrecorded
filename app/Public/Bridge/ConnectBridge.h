#pragma once
#include <vector>

#include <QObject>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include "engine/Public/Connect/ConnectClient.h"
#include "engine/Public/Core/EventBus.h"

class QQmlEngine;
class QJSEngine;

namespace unsignedhx {
    class Engine;

    /**
     * @brief Unrecorded Connect for QML (plan 10.10.5), as the singleton `Connect`.
     *
     * Mirrors Engine::Connect(): this device's group, the devices in it with what they play, who
     * plays (the authority), the pairing flow (code, QR, check code, approve) and transfers. When
     * another device plays, `remoteActive` is true and the player bar shows that device's track
     * and live position ("Playing on <device>", ADR-0205); its controls then act on that device
     * through the remote* methods. Everything another device says (names, titles) is plain text:
     * QML renders it with `Text.PlainText`.
     *
     * The group starts (connects) when the bridge is created if this device is in a group;
     * nothing is sent anywhere otherwise. Engine events arrive on the Connect thread and cross
     * with PostToGui. Commands never block.
     *
     * @note Works with no engine (QML tests): state stays empty, commands are ignored, and
     *       ApplySnapshot drives it.
     * @see docs/jam/CONNECT.md, docs/ui/QT_UI.md "Connect"
     */
    class ConnectBridge : public QObject {
        Q_OBJECT
        QML_NAMED_ELEMENT(Connect)
        QML_SINGLETON

        /** This device is in a group. */
        Q_PROPERTY(bool hasGroup READ HasGroup NOTIFY changed)
        /** "off", "connecting", "connected", "reconnecting". */
        Q_PROPERTY(QString connection READ GetConnection NOTIFY changed)
        /** [{id, name, type, isSelf, canPlay, active, state, videoId, title, artist, thumbnail, positionMs, durationMs, volume, muted}], this device first. */
        Q_PROPERTY(QVariantList devices READ GetDevices NOTIFY changed)
        /** The device that plays, "" if none. */
        Q_PROPERTY(QString activeDeviceId READ GetActiveDeviceId NOTIFY changed)
        /** Another device plays (the player bar shows it). */
        Q_PROPERTY(bool remoteActive READ IsRemoteActive NOTIFY changed)
        /** That device (a devices row), or empty. */
        Q_PROPERTY(QVariantMap remoteDevice READ GetRemoteDevice NOTIFY changed)
        /** Its position now, extrapolated while it plays (ms). */
        Q_PROPERTY(double remotePositionMs READ GetRemotePositionMs NOTIFY positionChanged)
        /** Pairing: {stage, inviter, code, qrSize, qrRows, expiresAtMs, sas, peerName, peerType, message}. stage: "none", "starting", "code", "requested", "confirm", "joining", "joiner-confirm", "done", "failed". */
        Q_PROPERTY(QVariantMap pairing READ GetPairing NOTIFY changed)
        /** "sending", "receiving" or "". */
        Q_PROPERTY(QString transfer READ GetTransfer NOTIFY changed)
        /** The group's server name. */
        Q_PROPERTY(QString serverLabel READ GetServerLabel NOTIFY changed)
        /** The phone remote's address ("https://52.19.60.1/connect/"). */
        Q_PROPERTY(QString remoteUrl READ GetRemoteUrl NOTIFY changed)
        /** This device's name. */
        Q_PROPERTY(QString deviceName READ GetDeviceName NOTIFY changed)

    public:
        /** @param InEngine The engine, or null (no-engine mode). */
        explicit ConnectBridge(Engine* InEngine, QObject* Parent = nullptr);
        ~ConnectBridge() override;

        /** QML singleton factory: the engine comes from AppContext. */
        static ConnectBridge* create(QQmlEngine* QmlEngine, QJSEngine* JsEngine);

        /** @brief Empty if Text can be a pairing code, else why not (pure). */
        Q_INVOKABLE static QString validateCode(const QString& Text);

        // --- Pairing and the group ---
        /** @brief Shows a code for a new device (makes the group if there is none). */
        Q_INVOKABLE void addDevice();
        /** @brief Joins the group of the device that shows Code. */
        Q_INVOKABLE void joinWithCode(const QString& Code);
        Q_INVOKABLE void approvePairing();
        Q_INVOKABLE void declinePairing();
        Q_INVOKABLE void cancelPairing();
        Q_INVOKABLE void dismissPairing();
        /** @brief Removes another device from the group. */
        Q_INVOKABLE void removeDevice(const QString& DeviceId);
        /** @brief This device leaves the group. */
        Q_INVOKABLE void leaveGroup();
        /** @brief Renames this device (connect.device_name). */
        Q_INVOKABLE void setDeviceName(const QString& Name);

        // --- Playback across devices ---
        /** @brief Moves playback to that device (this device's id = play here). */
        Q_INVOKABLE void transferTo(const QString& DeviceId);
        /** @brief Moves playback here. */
        Q_INVOKABLE void playHere();
        /** @brief Remote control of the playing device. */
        Q_INVOKABLE void remoteTogglePause();
        Q_INVOKABLE void remoteNext();
        Q_INVOKABLE void remotePrevious();
        Q_INVOKABLE void remoteSeek(double PositionMs);
        /** @brief Linear 0..1, like PlayerBridge. */
        Q_INVOKABLE void setRemoteVolume(double Linear);
        /** @brief The app's volume changed (presence). Linear 0..1. */
        Q_INVOKABLE void reportLocalVolume(double Linear, bool bMuted);

        bool HasGroup() const { return Snap.bHasGroup; }
        QString GetConnection() const;
        QVariantList GetDevices() const;
        QString GetActiveDeviceId() const;
        bool IsRemoteActive() const;
        QVariantMap GetRemoteDevice() const;
        double GetRemotePositionMs() const;
        QVariantMap GetPairing() const;
        QString GetTransfer() const;
        QString GetServerLabel() const;
        QString GetRemoteUrl() const;
        QString GetDeviceName() const;

        /**
         * @brief QML tests only (ignored when an engine is attached): a snapshot from a map
         *        {self: {...}, devices: [{id, name, type, canPlay, state, videoId, title, artist,
         *        positionMs, durationMs}], active: id, pairing: {stage, code, qr, sas, peerName, message}}.
         */
        Q_INVOKABLE void simulateForTest(const QVariantMap& State);

        /** @brief Applies a snapshot (tests drive the bridge without an engine). */
        void ApplySnapshot(const ConnectSnapshot& Snapshot);

    signals:
        /** Anything changed. */
        void changed();
        /** The remote position ticked. */
        void positionChanged();
        /** A notice for the toast host. */
        void toast(const QString& message);
        /** Another device asked for this volume (linear 0..1) or mute. */
        void volumeRequested(double volume, bool hasMute, bool muted);

    private:
        /** One device as a QML row. */
        QVariantMap Row(const ConnectDeviceView& D) const;
        /** The configured servers (jam.server) for a new group and for codes. */
        JamServerPlan ServerPlan() const;
        /** The active remote device, or null. */
        const ConnectDeviceView* Remote() const;

        /** The engine (null in QML tests). */
        Engine* EngineRef = nullptr;
        /** Last snapshot. */
        ConnectSnapshot Snap;
        /** Ticks remotePositionMs while a remote device plays. */
        QTimer Ticker;
        /** The QR of the pairing link (rows of '1'/'0'), rebuilt when it changes. */
        QVariantList QrRows;
        /** What QrRows encodes. */
        std::string QrFor;
        /** Event subscriptions (last: released first). */
        std::vector<EventSubscription> Subscriptions;
    };
} // namespace unsignedhx
