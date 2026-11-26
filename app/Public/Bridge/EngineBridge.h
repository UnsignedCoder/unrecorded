#pragma once
#include <QObject>
#include <QString>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

#include "engine/Public/Core/EventBus.h"
#include "engine/Public/Core/Result.h"

class QQmlEngine;
class QJSEngine;

namespace unsignedhx {
    class Engine;

    /**
     * @brief The QML-facing facade for app-wide engine state: account, backend, network, library.
     *
     * Every engine capability the UI needs goes through bridge QObjects like this one, never
     * through QML reaching into engine types. That keeps `engine/` Qt-free and gives skins a
     * documented, stable surface (docs/ui/THEMING_AND_SKINS.md, skin API).
     *
     * Engine events arrive on worker threads. Each subscription re-posts to the GUI thread
     * (PostToGui) before a property changes (plan 6.2.2).
     *
     * @note Works with no engine (AppContext unset): Phase 0 properties only. This keeps QML
     *       tests and skin previews running without a network.
     * @see docs/ui/QT_UI.md, docs/ENGINE_API.md
     */
    class EngineBridge : public QObject {
        Q_OBJECT
        QML_ELEMENT
        QML_SINGLETON

        /** Engine version string, from CMake's project(VERSION). */
        Q_PROPERTY(QString engineVersion READ GetEngineVersion CONSTANT)
        /** Engine API level the UI was built against. */
        Q_PROPERTY(int apiVersion READ GetApiVersion CONSTANT)
        /** Folder holding the logs, shown in About and Settings. */
        Q_PROPERTY(QString logsDirectory READ GetLogsDirectory CONSTANT)
        /** A Google session is loaded. */
        Q_PROPERTY(bool signedIn READ IsSignedIn NOTIFY accountChanged)
        /** Account display name / handle / avatar URL (empty until read). */
        Q_PROPERTY(QString accountName READ GetAccountName NOTIFY accountChanged)
        Q_PROPERTY(QString accountHandle READ GetAccountHandle NOTIFY accountChanged)
        Q_PROPERTY(QString accountPhoto READ GetAccountPhoto NOTIFY accountChanged)
        /** YouTube Music Premium (gates the native engine). */
        Q_PROPERTY(bool premium READ IsPremium NOTIFY accountChanged)
        /** "native" or "fallback". */
        Q_PROPERTY(QString backend READ GetBackend NOTIFY backendChanged)
        /** Why that backend (shown in Settings). */
        Q_PROPERTY(QString backendReason READ GetBackendReason NOTIFY backendChanged)
        /** Show the "playing through YouTube's own player" banner (native broke, plan 3.7). */
        Q_PROPERTY(bool showFallbackBanner READ GetShowFallbackBanner NOTIFY backendChanged)
        /** Network state (offline banner, plan 6.5.3). */
        Q_PROPERTY(bool online READ IsOnline NOTIFY onlineChanged)
        /** A library sync is running. */
        Q_PROPERTY(bool syncing READ IsSyncing NOTIFY syncChanged)
        /** "Syncing playlists 4/12" while syncing. */
        Q_PROPERTY(QString syncStatus READ GetSyncStatus NOTIFY syncChanged)
        /** Library snapshot changes bump this (models re-read). */
        Q_PROPERTY(int libraryRevision READ GetLibraryRevision NOTIFY libraryChanged)
        /** Oldest Edge WebView2 runtime sign-in and the fallback player accept (7.14: the "update WebView2" message). */
        Q_PROPERTY(QString webViewMinimumVersion READ GetWebViewMinimumVersion CONSTANT)

    public:
        /** @param InEngine The engine, or null (no-engine mode). */
        explicit EngineBridge(Engine* InEngine, QObject* Parent = nullptr);
        ~EngineBridge() override;

        /** QML singleton factory: the engine comes from AppContext. */
        static EngineBridge* create(QQmlEngine* QmlEngine, QJSEngine* JsEngine);

        QString GetEngineVersion() const;
        int GetApiVersion() const;
        QString GetLogsDirectory() const;
        bool IsSignedIn() const { return bSignedIn; }
        QString GetAccountName() const { return AccountName; }
        QString GetAccountHandle() const { return AccountHandle; }
        QString GetAccountPhoto() const { return AccountPhoto; }
        bool IsPremium() const { return bPremium; }
        QString GetBackend() const { return Backend; }
        QString GetBackendReason() const { return BackendReason; }
        bool GetShowFallbackBanner() const { return bShowFallbackBanner; }
        bool IsOnline() const { return bOnline; }
        bool IsSyncing() const { return bSyncing; }
        QString GetSyncStatus() const { return SyncStatus; }
        int GetLibraryRevision() const { return LibraryRevision; }
        QString GetWebViewMinimumVersion() const;

        /** @brief Opens the Google sign-in window. `signInFinished(ok, message)` follows. */
        Q_INVOKABLE void signIn();
        /** @brief Deletes the stored session. */
        Q_INVOKABLE void signOut();
        /** @brief Starts a library sync (F5). */
        Q_INVOKABLE void syncLibrary();
        /**
         * @brief Local library search, instant (under 5 ms).
         * @return [{videoId, title, artistsText, playlistId, score}].
         */
        Q_INVOKABLE QVariantList searchLibrary(const QString& Query, const QString& PlaylistId = {}) const;
        /** @brief Plays tracks (maps as produced by the models) starting at Index. */
        Q_INVOKABLE void playTracks(const QVariantList& Tracks, int Index, const QString& ContextTitle = {});
        /** @brief Starts a radio from a track. */
        Q_INVOKABLE void playRadio(const QString& VideoId);
        /** @brief Like / dislike / clear ("like", "dislike", "none"). */
        Q_INVOKABLE void rateTrack(const QString& VideoId, const QString& Rating);
        /** @brief Image source for artwork through the cached provider (`image://thumb/...`). */
        Q_INVOKABLE QString artUrl(const QString& Url, int SizePx = 226) const;
        /** @brief True if the track can play now (online, or downloaded): rows grey out otherwise. */
        Q_INVOKABLE bool isPlayable(const QString& VideoId) const;

        // --- Error UX (7.14) ---
        /** @brief Shows a message in the shell's toast area (pages and skins use this instead of their own popups). */
        Q_INVOKABLE void showToast(const QString& Message) { emit toast(Message); }
        /** @brief Routes a sign-in failure: WebViewOutdated → webViewOutdated(), anything else → signInFinished(false). Public for tests. */
        void ReportSignInFailure(ErrorCode Code, const QString& Message);

    signals:
        void accountChanged();
        void backendChanged();
        void onlineChanged();
        void syncChanged();
        void libraryChanged();
        void signInFinished(bool ok, const QString& message);
        /** Sign-in (or the fallback player) refused an outdated WebView2 runtime; `requiredVersion` is the minimum. */
        void webViewOutdated(const QString& requiredVersion, const QString& detail);
        /** A non-blocking message for the toast area (errors from commands). */
        void toast(const QString& message);

    private:
        Engine* EngineRef = nullptr;
        bool bSignedIn = false;
        QString AccountName;
        QString AccountHandle;
        QString AccountPhoto;
        bool bPremium = false;
        QString Backend = QStringLiteral("native");
        QString BackendReason;
        bool bShowFallbackBanner = false;
        bool bOnline = true;
        bool bSyncing = false;
        QString SyncStatus;
        int LibraryRevision = 0;
        std::vector<EventSubscription> Subscriptions;
    };
} // namespace unsignedhx
