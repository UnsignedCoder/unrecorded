#pragma once
#include <filesystem>
#include <vector>

#include <QObject>
#include <QString>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

#include "engine/Public/Api/Events.h"
#include "engine/Public/Core/EventBus.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/InnerTube/AccountManager.h"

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
        /**
         * The account switcher's rows (1.7.3): [{name, handle, byline, photo, selected, brand,
         * hasChannel, disabled, authUser, isDefault, canBeDefault}]. No page ids, account keys
         * or emails: QML switches and sets the default by row index.
         */
        Q_PROPERTY(QVariantList accounts READ GetAccounts NOTIFY accountsChanged)
        /** v13: a default account is set (it may not be in the loaded rows). */
        Q_PROPERTY(bool hasDefaultAccount READ HasDefaultAccount NOTIFY accountsChanged)
        /** v13: display name of the default account if it is in the loaded rows, else empty. */
        Q_PROPERTY(QString defaultAccountName READ GetDefaultAccountName NOTIFY accountsChanged)
        /** The accounts list is being fetched. */
        Q_PROPERTY(bool accountsLoading READ IsAccountsLoading NOTIFY accountsChanged)
        /** A switch is running (pages show their placeholders until identityChanged). */
        Q_PROPERTY(bool switchingAccount READ IsSwitchingAccount NOTIFY accountsChanged)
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
        /**
         * Why the running sync runs (v8, ADR-0170): "sign-in", "account-switch", "first-start",
         * "startup", "periodic", "focus" or "manual"; empty when idle. The indicator's tooltip.
         */
        Q_PROPERTY(QString syncTrigger READ GetSyncTrigger NOTIFY syncChanged)
        /** Library snapshot changes bump this (models re-read). */
        Q_PROPERTY(int libraryRevision READ GetLibraryRevision NOTIFY libraryChanged)
        /** Oldest Edge WebView2 runtime sign-in and the fallback player accept (7.14: the "update WebView2" message). */
        Q_PROPERTY(QString webViewMinimumVersion READ GetWebViewMinimumVersion CONSTANT)
        /** True where the sign-in screen can import a cookies.txt (Android's picker, 14.4.3). */
        Q_PROPERTY(bool canImportCookies READ CanImportCookies CONSTANT)

    public:
        /**
         * @param InEngine The engine, or null (no-engine mode).
         * @param InSettingsFile settings.json, where the active identity and the default account
         *        (`account.default_key`, read here) are remembered (empty = don't persist: tests).
         */
        explicit EngineBridge(Engine* InEngine, QObject* Parent = nullptr, std::filesystem::path InSettingsFile = {});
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
        QVariantList GetAccounts() const;
        bool IsAccountsLoading() const { return bAccountsLoading; }
        bool HasDefaultAccount() const { return !DefaultKey.empty(); }
        QString GetDefaultAccountName() const;
        bool IsSwitchingAccount() const { return bSwitchingAccount; }
        QString GetBackend() const { return Backend; }
        QString GetBackendReason() const { return BackendReason; }
        bool GetShowFallbackBanner() const { return bShowFallbackBanner; }
        bool IsOnline() const { return bOnline; }
        bool IsSyncing() const { return bSyncing; }
        QString GetSyncStatus() const { return SyncStatus; }
        QString GetSyncTrigger() const { return SyncTrigger; }
        int GetLibraryRevision() const { return LibraryRevision; }
        QString GetWebViewMinimumVersion() const;
        bool CanImportCookies() const;

        /** @brief Opens the Google sign-in window. `signInFinished(ok, message)` follows. */
        Q_INVOKABLE void signIn();
        /** @brief Google's add-account page (1.7.3): another account joins the session. `signInFinished` follows. */
        Q_INVOKABLE void addAccount();
        /**
         * @brief Android (14.4.3): the system file picker for a cookies.txt export instead of the
         *        WebView; the file is read once and parsed by the desktop's importer. `signInFinished` follows.
         */
        Q_INVOKABLE void importCookies();
        /** @brief Deletes the stored session. */
        Q_INVOKABLE void signOut();
        /** @brief Fetches the account switcher's list (one rate-limited request; ignored while one is running). */
        Q_INVOKABLE void refreshAccounts();
        /**
         * @brief Switches to the identity in row Row of `accounts`. The engine re-checks the list,
         *        swaps library/queue/history and re-reads the account; `identityChanged` follows.
         */
        Q_INVOKABLE void switchAccount(int Row);
        /** @brief Replaces the rows (tests and the engine callback). Public for tests. */
        void SetAccountRows(std::vector<AccountListEntry> Rows);
        /**
         * @brief Remembers Identity in settings.json (`account.auth_user`, `account.page_id`): re-read,
         *        set, save, like SettingsBridge. Public for tests.
         */
        static bool PersistIdentity(const std::filesystem::path& SettingsFile, const AccountIdentity& Identity);
        /**
         * @brief Makes the account in row Row of `accounts` the one Unrecorded opens whenever it
         *        is signed in (v13, `account.default_key`). Rows without an account key can't be
         *        the default; takes effect at the next start.
         */
        Q_INVOKABLE void setDefaultAccount(int Row);
        /** @brief Removes the default account: the next start opens the remembered account again. */
        Q_INVOKABLE void clearDefaultAccount();
        /**
         * @brief v16: removes the account at Row (not the active one) from Unrecorded: it leaves
         *        the switcher and the account menu and its files on this PC are deleted. Google keeps
         *        it in the browser session (no per-account sign-out exists); a full sign-out ends that.
         *        Clears the default account first if it was this one.
         */
        Q_INVOKABLE void removeAccount(int Row);
        /** @brief v16: "Add back" for a removed account at Row. */
        Q_INVOKABLE void restoreAccount(int Row);
        /**
         * @brief Writes `account.default_key` (empty clears it): re-read, set, save, like
         *        PersistIdentity. Only a valid 16-hex key or empty is written. Public for tests.
         */
        static bool PersistDefaultAccount(const std::filesystem::path& SettingsFile, const std::string& Key);
        /** @brief "Your default account isn't signed in, so Unrecorded opened <name>." Public for tests. */
        static QString DefaultUnavailableMessage(const QString& OpenedName);
        /** @brief Starts a library sync (F5). Joins one that is already running. */
        Q_INVOKABLE void syncLibrary();
        /**
         * @brief Applies a library sync progress event (GUI thread): the indicator, and a toast
         *        when a sync the user waits on fails (background ones fail quietly). Public for tests.
         */
        void ApplySyncProgress(const Events::LibrarySyncProgress& Progress);
        /** @brief "Syncing playlists 4/12" for a progress event. Public for tests. */
        static QString FormatSyncStatus(const std::string& Stage, int Done, int Total);
        /** @brief Forwards the window going to the background or coming back (focus sync, ADR-0170). Public for tests. */
        void OnApplicationStateChanged(Qt::ApplicationState State);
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
        /**
         * @brief Like artUrl, but `image://thumbmem/...` when the decoded artwork is already in
         *        memory this session (ArtMemory, ADR-0188): Artwork then loads it synchronously.
         */
        Q_INVOKABLE QString artSource(const QString& Url, int SizePx = 226) const;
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
        /** The account switcher's rows or loading state changed. */
        void accountsChanged();
        /** The engine now acts as another identity: pages reload (`degraded` = fell back on its own). */
        void identityChanged(bool degraded);
        void signInFinished(bool ok, const QString& message);
        /** Sign-in (or the fallback player) refused an outdated WebView2 runtime; `requiredVersion` is the minimum. */
        void webViewOutdated(const QString& requiredVersion, const QString& detail);
        /** A non-blocking message for the toast area (errors from commands). */
        void toast(const QString& message);

    private:
        /** @brief Opens the sign-in screen; `bAddAccount` adds an account instead of replacing the session. */
        void StartSignIn(bool bAddAccount);

        Engine* EngineRef = nullptr;
        /** settings.json for PersistIdentity (empty = don't persist). */
        std::filesystem::path SettingsFile;
        /** The last accounts list (identities stay on this side of the bridge). */
        std::vector<AccountListEntry> AccountRows;
        /** v13: the default account's key (from settings.json; never handed to QML). Empty = none. */
        std::string DefaultKey;
        bool bAccountsLoading = false;
        bool bSwitchingAccount = false;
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
        /** Trigger of the running sync (empty when idle). */
        QString SyncTrigger;
        int LibraryRevision = 0;
        std::vector<EventSubscription> Subscriptions;
    };
} // namespace unsignedhx
