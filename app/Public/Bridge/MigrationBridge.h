#pragma once

#include <QObject>
#include <QString>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include <functional>
#include <vector>

#include "engine/Public/Core/EventBus.h"
#include "engine/Public/Core/Result.h"

class QQmlEngine;
class QJSEngine;

namespace unsignedhx {

    class Engine;
    struct MigrationSnapshot;
    struct MigrationReviewItem;

    /**
     * @brief The Spotify migration and two-way sync for QML (ADR-0191 to ADR-0195): QML singleton
     *        `Migration`, behind the "Migrate & sync" page.
     *
     * A thin adapter over Engine::Migration(): `state` mirrors MigrationSnapshot (refreshed on
     * Events::MigrationChanged), commands forward to the service and report problems through
     * `message` and toast(). It holds no Spotify token, code or verifier: the snapshot has none,
     * and the sign-in runs entirely in the engine. Every title in `state` and `reviewItems` is
     * untrusted text; the page shows it with Label (plain text only).
     *
     * Settings it reads (SettingsBridge validates them): `migration.spotify_client_id` (the
     * user's own Spotify app, 32 hex characters) and `migration.spotify_port` (the loopback port
     * registered as `http://127.0.0.1:<port>/callback`).
     *
     * The sign-in page opens in the system browser through QDesktopServices, which
     * ExternalUrlGuard checks (accounts.spotify.com/authorize only).
     *
     * @note GUI thread only; engine completions are posted back with PostToGui. With no engine
     *       (QML tests) every command reports "unavailable".
     */
    class MigrationBridge : public QObject {
        Q_OBJECT
        QML_NAMED_ELEMENT(Migration)
        QML_SINGLETON
        /** The service state (see SnapshotToVariant for the keys). */
        Q_PROPERTY(QVariantMap state READ GetState NOTIFY stateChanged)
        /** Songs waiting for review: [{key, title, artists, album, duration, confidence, candidates: [...]}]. */
        Q_PROPERTY(QVariantList reviewItems READ GetReviewItems NOTIFY reviewChanged)
        /** The user's own YouTube Music playlists (pairing): [{id, title, count}]. */
        Q_PROPERTY(QVariantList ytmPlaylists READ GetYtmPlaylists NOTIFY stateChanged)
        /** The last command's problem, or empty (plain text, ours or the engine's). */
        Q_PROPERTY(QString message READ GetMessage NOTIFY messageChanged)
        /** `http://127.0.0.1:<port>/callback`: what the user registers in their Spotify app. */
        Q_PROPERTY(QString redirectUri READ GetRedirectUri NOTIFY settingsChanged)
        /** The engine is there (false in QML tests). */
        Q_PROPERTY(bool available READ IsAvailable CONSTANT)

    public:
        /** @param InEngine The engine (null in QML tests). */
        explicit MigrationBridge(Engine* InEngine, QObject* Parent = nullptr);
        ~MigrationBridge() override;
        /** @brief QML singleton factory (uses AppContext's engine). */
        static MigrationBridge* create(QQmlEngine* QmlEngine, QJSEngine* JsEngine);

        /** @brief The snapshot as QML sees it. Pure, public for tests. Never carries a secret. */
        static QVariantMap SnapshotToVariant(const MigrationSnapshot& Snapshot);
        /** @brief Review items as QML sees them. Pure, public for tests. */
        static QVariantList ReviewToVariant(const std::vector<MigrationReviewItem>& Items);
        /** @brief True for a 32-character lower-case hex client id. */
        Q_INVOKABLE static bool isValidClientId(const QString& ClientId);
        /** @brief True for the sign-in page we open (https://accounts.spotify.com/authorize?...). */
        static bool IsAuthorizeUrl(const QUrl& Url);

        QVariantMap GetState() const { return State; }
        QVariantList GetReviewItems() const { return Review; }
        QVariantList GetYtmPlaylists() const;
        QString GetMessage() const { return Message; }
        QString GetRedirectUri() const;
        bool IsAvailable() const { return EngineRef != nullptr; }

        // --- Spotify ---
        /** @brief Signs in to Spotify in the browser with the client id and port from settings. */
        Q_INVOKABLE void connectSpotify();
        Q_INVOKABLE void cancelConnect();
        Q_INVOKABLE void disconnectSpotify();
        /** @brief Opens the Spotify developer dashboard (to create the user's own app). */
        Q_INVOKABLE bool openDeveloperDashboard() const;
        /** @brief Opens Spotify's privacy settings page, where the data export is requested. */
        Q_INVOKABLE bool openExportPage() const;
        /** @brief Puts redirectUri on the clipboard (step 3 of the setup guide). */
        Q_INVOKABLE void copyRedirectUri() const;
        /** @brief Tells the bridge a migration setting changed (redirectUri). */
        Q_INVOKABLE void settingsUpdated();

        // --- Source ---
        Q_INVOKABLE void loadFromSpotify();
        /** @param FolderOrFiles A folder URL or file URLs (file:// only). */
        Q_INVOKABLE void importExport(const QVariantList& FolderOrFiles);

        // --- Migration ---
        /** @param Selection {liked, playlists, playlistIndexes: [int], albums, artists} */
        Q_INVOKABLE void startMigration(const QVariantMap& Selection);
        Q_INVOKABLE void pause();
        Q_INVOKABLE void resume();
        Q_INVOKABLE void cancel();
        Q_INVOKABLE void clearJob();
        Q_INVOKABLE void refreshReview();
        /** @param VideoId A candidate's id, or "" to skip the song. */
        Q_INVOKABLE void resolveReview(const QString& Key, const QString& VideoId);
        /** @brief Searches with the user's words; the answer arrives as reviewSearchResults. */
        Q_INVOKABLE void searchForReview(const QString& Key, const QString& Query);
        Q_INVOKABLE void applyReview();

        // --- Sync ---
        /**
         * @param Mode "merge", "ytm" (YouTube Music is the source of truth) or "spotify".
         * @param Pairs [{liked: bool} | {spotifyId, ytmId, name}]
         */
        Q_INVOKABLE void previewSync(const QString& Mode, const QVariantList& Pairs);
        Q_INVOKABLE void confirmSync();
        Q_INVOKABLE void discardSync();
        Q_INVOKABLE void setSyncEnabled(bool bEnabled);
        Q_INVOKABLE void setPollMinutes(int Minutes);
        Q_INVOKABLE void syncNow();
        Q_INVOKABLE void previewSyncNow();
        Q_INVOKABLE void resolvePending(const QString& PairId, bool bApply);
        Q_INVOKABLE void undoLastSync(const QString& PairId);
        Q_INVOKABLE void removePair(const QString& PairId);

    signals:
        void stateChanged();
        void reviewChanged();
        void messageChanged();
        void settingsChanged();
        /** @brief A short notice for the toast host. */
        void toast(const QString& Text);
        /** @brief Candidates for a manual review search. */
        void reviewSearchResults(const QString& Key, const QVariantList& Candidates);

    private:
        /** Reads the service state (GUI thread). */
        void Refresh();
        /** Sets `message` (empty clears it). */
        void SetMessage(const QString& Text);
        /** A completion that posts the outcome back and reports a failure. */
        std::function<void(Result<void>)> Report(const QString& Success = {});
        /** False (and a message) without an engine. */
        bool Ready();

        /** Not owned. */
        Engine* EngineRef = nullptr;
        QVariantMap State;
        QVariantList Review;
        QString Message;
        std::vector<EventSubscription> Subscriptions;
    };

} // namespace unsignedhx
