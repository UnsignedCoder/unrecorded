#pragma once
#include <vector>

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include "engine/Public/Core/EventBus.h"
#include "engine/Public/Jam/JamClient.h"

class QQmlEngine;
class QJSEngine;

namespace unsignedhx {
    class Engine;

    /**
     * @brief The Jam for QML (plan 10.7), as the singleton `Jam`.
     *
     * Mirrors Engine::Jam(): the room (participants with a host badge, now playing, the queue
     * with "added by", chat), the connection and sync state ("Resyncing" pill, "Unavailable in
     * your region", hard-seek-only), and the commands. Everything a participant sent is
     * **plain text** and a **claim** (ADR-0063): names, avatars and channel ids are shown as
     * what someone says about themselves, never as a verified account; QML renders all of it
     * with `Text.PlainText`. Avatars load only through the image provider's host allowlist.
     *
     * Engine events arrive on the Jam thread and cross with PostToGui. Commands never block.
     *
     * @note Works with no engine (QML tests): state stays empty, commands are ignored; the
     *       pure helpers (validateJoinInput) still work.
     * @see docs/ui/QT_UI.md "The Jam", docs/jam/JAM_CLIENT_SYNC.md
     */
    class JamBridge : public QObject {
        Q_OBJECT
        QML_NAMED_ELEMENT(Jam)
        QML_SINGLETON

        /** In a Jam (connecting, connected or reconnecting). */
        Q_PROPERTY(bool active READ IsActive NOTIFY changed)
        /** "idle", "connecting", "connected", "reconnecting", "ended". */
        Q_PROPERTY(QString connection READ GetConnection NOTIFY changed)
        /** We hold the host seat. */
        Q_PROPERTY(bool isHost READ IsHost NOTIFY changed)
        /** Room name. */
        Q_PROPERTY(QString roomName READ GetRoomName NOTIFY changed)
        /** `unrecorded://jam/<token>` to share (empty until known). */
        Q_PROPERTY(QString shareLink READ GetShareLink NOTIFY changed)
        /** [{id, name, avatar, channelId, isHost, isSelf}], host first. */
        Q_PROPERTY(QVariantList participants READ GetParticipants NOTIFY changed)
        /** {itemId, videoId, title, artist, thumbnail, durationMs, addedBy, playing} or empty. */
        Q_PROPERTY(QVariantMap nowPlaying READ GetNowPlaying NOTIFY changed)
        /** [{itemId, videoId, title, artist, thumbnail, durationMs, addedBy}] (addedBy = claimed name). */
        Q_PROPERTY(QVariantList queue READ GetQueue NOTIFY changed)
        /** [{id, name, text, isSelf}], oldest first (last 50). */
        Q_PROPERTY(QVariantList chat READ GetChat NOTIFY chatChanged)
        /** Sync state: "idle", "loading", "waiting", "in-sync", "correcting", "seeking", "unavailable", "open-loop", "resyncing". */
        Q_PROPERTY(QString syncState READ GetSyncState NOTIFY changed)
        /** Smoothed drift in ms (diagnostics). */
        Q_PROPERTY(int driftMs READ GetDriftMs NOTIFY changed)
        /** Show the "Resyncing" pill. */
        Q_PROPERTY(bool resyncing READ IsResyncing NOTIFY changed)
        /** The current track can't play here ("Unavailable in your region"). */
        Q_PROPERTY(bool unavailableHere READ IsUnavailableHere NOTIFY changed)
        /** Fallback backend: hard-seek-only sync (flagged in the UI, 10.6.7). */
        Q_PROPERTY(bool hardSeekOnly READ IsHardSeekOnly NOTIFY changed)
        /** Why the Jam ended (user-facing), when connection is "ended". */
        Q_PROPERTY(QString endReason READ GetEndReason NOTIFY changed)
        /** The server's name ("Europe (Ireland)") or URL (custom). */
        Q_PROPERTY(QString serverLabel READ GetServerLabel NOTIFY changed)
        /** ADR-0190: "verified" (signed with a pinned key), "verifying", "unverified" (no pinned key: TLS only) or "". */
        Q_PROPERTY(QString serverTrust READ GetServerTrust NOTIFY changed)
        /** Public fingerprint of the server key that signed ("a1b2 c3d4 e5f6 0718"), when verified. */
        Q_PROPERTY(QString serverKeyFingerprint READ GetServerKeyFingerprint NOTIFY changed)
        /** The 12 reactions. */
        Q_PROPERTY(QStringList reactionSet READ GetReactionSet CONSTANT)
        /** Chat cap (characters). */
        Q_PROPERTY(int chatMaxChars READ GetChatMaxChars NOTIFY changed)

    public:
        /** @param InEngine The engine, or null (no-engine mode). */
        explicit JamBridge(Engine* InEngine, QObject* Parent = nullptr);
        ~JamBridge() override;

        /** QML singleton factory: the engine comes from AppContext. */
        static JamBridge* create(QQmlEngine* QmlEngine, QJSEngine* JsEngine);

        /** @brief Empty if Text is a Jam link or join token, else the reason (pure, for live field validation). */
        Q_INVOKABLE static QString validateJoinInput(const QString& Text);

        // --- Commands ---
        /** @brief Starts a Jam on the configured server (jam.server; ServerPlan). */
        Q_INVOKABLE void start(const QString& RoomName);
        /** @brief Joins by link or token on the configured server. */
        Q_INVOKABLE void join(const QString& LinkOrToken);
        /** @brief Leaves. */
        Q_INVOKABLE void leave();
        /** @brief Adds tracks (model maps from any page) to the room queue. */
        Q_INVOKABLE void addTracks(const QVariantList& Tracks);
        /** @brief Sends a chat line (plain text). */
        Q_INVOKABLE void sendChat(const QString& Text);
        /** @brief Sends a reaction (one of reactionSet). */
        Q_INVOKABLE void react(const QString& Emoji);
        /** @brief Host transport. */
        Q_INVOKABLE void play();
        Q_INVOKABLE void pause();
        Q_INVOKABLE void skip();
        /** @brief Host: removes an upcoming item. */
        Q_INVOKABLE void removeItem(const QString& ItemId);
        /** @brief Host: kicks a participant. */
        Q_INVOKABLE void kick(const QString& ParticipantId);
        /** @brief Host: hands over the host seat. */
        Q_INVOKABLE void transferHost(const QString& ParticipantId);
        /** @brief Host: new join link (the old one stops working). */
        Q_INVOKABLE void rotateLink();
        /** @brief Copies the share link to the clipboard. */
        Q_INVOKABLE void copyLink();

        bool IsActive() const;
        QString GetConnection() const;
        bool IsHost() const { return Snap.bIsHost; }
        QString GetRoomName() const;
        QString GetShareLink() const;
        QVariantList GetParticipants() const;
        QVariantMap GetNowPlaying() const;
        QVariantList GetQueue() const;
        QVariantList GetChat() const { return Chat; }
        QString GetSyncState() const;
        int GetDriftMs() const { return static_cast<int>(Snap.Sync.DriftMs); }
        bool IsResyncing() const { return Snap.bResyncing && IsActive(); }
        bool IsUnavailableHere() const { return Snap.Sync.bUnavailableHere; }
        bool IsHardSeekOnly() const { return Snap.Sync.bHardSeekOnly; }
        QString GetEndReason() const;
        QString GetServerLabel() const;
        QString GetServerTrust() const;
        QString GetServerKeyFingerprint() const;
        QStringList GetReactionSet() const;
        int GetChatMaxChars() const { return Snap.Limits.ChatMaxChars; }

        /** @brief Applies a snapshot (tests drive the bridge without an engine). */
        void ApplySnapshot(const JamClientSnapshot& Snapshot);

    signals:
        /** Room/connection/sync state changed. */
        void changed();
        /** The chat list changed. */
        void chatChanged();
        /** A reaction to float up (emoji, count). */
        void reaction(const QString& emoji, int count);
        /** A notice for the toast host ("You're the DJ now", "Slow down a little"). */
        void toast(const QString& message);

    private:
        /**
         * The servers to use (`jam.server`: auto, a built-in id or custom; `jam.server_url` for custom).
         * @param bJoin Join looks the token up on every built-in server; Create uses one.
         */
        JamServerPlan ServerPlan(bool bJoin) const;
        /** Claimed display name of a participant id ("Someone" if unknown). */
        QString NameOf(const std::string& ParticipantId) const;

        /** The engine (null in QML tests). */
        Engine* EngineRef = nullptr;
        /** Last snapshot. */
        JamClientSnapshot Snap;
        /** Chat as QML values. */
        QVariantList Chat;
        /** Event subscriptions (last: released first). */
        std::vector<EventSubscription> Subscriptions;
    };
} // namespace unsignedhx
