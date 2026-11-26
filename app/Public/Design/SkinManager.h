#pragma once
#include <filesystem>

#include <QByteArray>
#include <QFileSystemWatcher>
#include <QHash>
#include <QMutex>
#include <QObject>
#include <QPointer>
#include <QQmlAbstractUrlInterceptor>
#include <QQmlNetworkAccessManagerFactory>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

class QQmlEngine;
class QJSEngine;
class QNetworkAccessManager;

namespace unsignedhx {
    /**
     * @brief Refuses every network request made from QML (plan 6.7.4).
     *
     * Our own UI needs none (artwork goes through the image://thumb provider and the engine),
     * so the whole QML layer is offline: a skin can't send data anywhere with XMLHttpRequest, a
     * remote `source:` or a remote import.
     */
    class OfflineQmlNetworkFactory final : public QQmlNetworkAccessManagerFactory {
    public:
        QNetworkAccessManager* create(QObject* Parent) override;
    };

    /**
     * @brief Vets every URL the QML engine loads (Image/Loader sources, imports, rich-text images).
     *
     * The network factory doesn't see `file:` loads, and on Windows `file://host/share/x` is a
     * UNC path: opening it makes Windows connect over SMB/WebDAV and send the user's NTLM hash
     * (CWE-1236-style leak, the reason every QML Text is PlainText). This interceptor:
     * - allows `qrc:`, `image:` (our providers) and `data:`;
     * - allows `file:` only for local paths (no host, no `//`/`\\` UNC form, no NTFS alternate
     *   data stream `file.qml:stream`) under the allowed roots (the app folder);
     * - under the skins root, allows only the **active** skin's folder (M6: a trusted skin can't
     *   import another, unvetted skin folder), and refuses a skin `qmldir` that would load native
     *   code (SkinManager::QmldirLoadsNativeCode, checked again at load time);
     * - refuses everything else (http, https, ftp, UNC, files elsewhere).
     * @note intercept() runs on the QML type loader thread too; the active skin folder is
     *       guarded by a mutex.
     */
    class SafeUrlInterceptor final : public QQmlAbstractUrlInterceptor {
    public:
        /**
         * @param InAllowedRoots Folders whose files QML may load (the app folder).
         * @param InSkinsRoot The skins folder; only the active skin's subfolder of it is loadable.
         */
        explicit SafeUrlInterceptor(QStringList InAllowedRoots, const QString& InSkinsRoot = {});
        QUrl intercept(const QUrl& Url, DataType Type) override;
        /** @brief The decision alone (tests). */
        bool IsAllowed(const QUrl& Url, DataType Type = UrlString) const;
        /** @brief The one skin folder under the skins root that QML may load from ("" = none). */
        void SetActiveSkinDir(const QString& Dir);

    private:
        /** Absolute, cleaned folder paths with a trailing '/'. */
        QStringList AllowedRoots;
        /** Cleaned skins root with a trailing '/', or empty. */
        QString SkinsRoot;
        /** Guards ActiveSkinDir (GUI thread writes, type loader thread reads). */
        mutable QMutex Mutex;
        /** Cleaned active skin folder with a trailing '/', or empty. */
        QString ActiveSkinDir;
    };

    /**
     * @brief QML skins (plan 6.7): folders that replace shell components, with hot reload.
     *
     * Layout: `%APPDATA%/.../skins/<id>/skin.json` + `<Component>.qml` per override.
     * ```
     * { "name": "Compact", "version": "1.0", "author": "me", "overrides": ["PlayerBar"] }
     * ```
     * Rules (skins are **code**, THEMING_AND_SKINS.md):
     * - only components in OverridableComponents() can be replaced, by a file with exactly that name
     *   in the skin's own folder (no sub-paths); the manifest is ≤16 KB JSON;
     * - a skin runs only after the user accepted the "skins are code" warning for **its exact
     *   content**: consent stores a SHA-256 over the folder (settings `ui.skins.consent`,
     *   id → hex digest). Any later change to any file means "not consented" again;
     * - no native code: a skin may not contain executables/libraries, symlinks or junctions, or a
     *   `qmldir` with `plugin`/`optional plugin`/`classname`/`linktarget`/`prefer` (InspectFolder);
     * - QML has no network (OfflineQmlNetworkFactory) and no file APIs;
     * - edits to the active skin's files: with skin developer mode (settings `ui.skins.devMode`,
     *   not settable from QML) they reload live and the consent follows the new content; without
     *   it the app goes back to the built-in look and asks for consent again.
     */
    class SkinManager : public QObject {
        Q_OBJECT
        QML_ELEMENT
        QML_SINGLETON
        /** [{id, name, author, version, overrides, trusted, problems}] */
        Q_PROPERTY(QVariantList skins READ GetSkins NOTIFY skinsChanged)
        /** Active skin id, "" = the built-in look. */
        Q_PROPERTY(QString activeId READ GetActiveId NOTIFY activeChanged)
        /** Bumped on every (re)load; componentUrl() includes it so Loaders re-create. */
        Q_PROPERTY(int revision READ GetRevision NOTIFY activeChanged)
        /** Skin developer mode (read-only from QML: a skin must not be able to turn it on). */
        Q_PROPERTY(bool devMode READ IsDevMode CONSTANT)

    public:
        SkinManager(std::filesystem::path InSkinsDir, std::filesystem::path InSettingsFile, QObject* Parent = nullptr);
        static SkinManager* create(QQmlEngine* QmlEngine, QJSEngine* JsEngine);

        /** @brief Shell components a skin may replace. */
        static const QStringList& OverridableComponents();

        QVariantList GetSkins() const;
        QString GetActiveId() const { return ActiveId; }
        int GetRevision() const { return Revision; }

        /**
         * @brief URL for a shell component: the active skin's file if it overrides Name, else the
         *        built-in one (`qrc:/qt/qml/YtmDesktop/qml/shell/<Name>.qml`).
         */
        Q_INVOKABLE QUrl componentUrl(const QString& Name) const;
        /**
         * @brief Activates a skin. If the user hasn't trusted it yet, emits consentNeeded and
         *        returns false (the UI shows the warning, then calls trust()).
         */
        Q_INVOKABLE bool activate(const QString& Id);
        /** @brief The user accepted the warning for this skin: remember it and activate. */
        Q_INVOKABLE bool trust(const QString& Id);
        /** @brief Back to the built-in look. */
        Q_INVOKABLE void deactivate();
        /** @brief Rescans the skins folder. */
        Q_INVOKABLE void rescan();
        /** @brief The skins folder as a URL (to open it in Explorer). */
        Q_INVOKABLE QUrl folderUrl() const;

        /** @brief The QML engine whose component cache is cleared on hot reload. */
        void SetEngine(QQmlEngine* Engine) { QmlEngine = Engine; }
        /** @brief Restores the saved active skin (only if still trusted and valid). */
        void RestoreSaved();
        /** @brief Valid skin id: lower-case letters, digits, '-' and '_' (folder names). Public for tests. */
        static bool IsValidId(const QString& Id);
        /** @brief Skin developer mode: hot reload re-consents automatically. */
        bool IsDevMode() const { return bDevMode; }
        /** @brief Sets developer mode (C++ only: settings or tests, never QML). */
        void SetDevMode(bool bInDevMode) { bDevMode = bInDevMode; }
        /** @brief The interceptor to confine to the active skin's folder (optional, not owned). */
        void SetUrlInterceptor(SafeUrlInterceptor* InGuard);

        /** @brief Result of InspectFolder. */
        struct Inspection {
            /** Why the folder can't be a skin (empty = fine). */
            QStringList Problems;
            /** SHA-256 hex over the sorted (relative path, size, bytes) of every file. */
            QString Digest;
            /** Every file (absolute paths), for the watcher. */
            QStringList Files;
            /** Every folder including the root (absolute paths), for the watcher. */
            QStringList Dirs;
        };
        /**
         * @brief Walks a skin folder once: refuses native code (executable/library suffixes, PE/ELF/
         *        Mach-O headers, plugin-bearing `qmldir`), links, and oversized skins, and hashes it.
         * @param Dir The skin folder.
         */
        static Inspection InspectFolder(const QString& Dir);
        /** @brief True if a qmldir's text has a directive that makes the QML engine load a library. */
        static bool QmldirLoadsNativeCode(const QByteArray& Text);
        /**
         * @brief Pins where the QML engine may import modules and load plugins from: import paths
         *        are reduced to `qrc:` and the app folder (drops QML_IMPORT_PATH / QML2_IMPORT_PATH
         *        and the Qt build prefix), and plugins load only next to their own qmldir (`.`).
         * @param Engine The engine to harden, before anything is loaded.
         * @param AppDir The application folder.
         */
        static void HardenEngine(QQmlEngine& Engine, const QString& AppDir);

    signals:
        void skinsChanged();
        void activeChanged();
        /** The user must accept the "skins are code" warning first (also after the skin changed). */
        void consentNeeded(const QString& id, const QString& name);
        /** A skin file changed and was reloaded. */
        void reloaded();

    private:
        struct Manifest {
            QString Id;
            QString Name;
            QString Author;
            QString Version;
            QStringList Overrides;
            QStringList Problems;
            /** InspectFolder digest of the whole folder. */
            QString Digest;
            /** Watcher targets. */
            QStringList Files;
            QStringList Dirs;
            bool bValid = false;
        };
        Manifest Read(const QString& Id) const;
        /** True if the user consented to exactly this content of the skin. */
        bool IsConsented(const QString& Id, const QString& Digest) const;
        /** Records what the consent prompt was shown for and emits consentNeeded. */
        void AskConsent(const Manifest& M);
        /** Points the URL interceptor at the active skin (or none). */
        void SyncInterceptor();
        void Watch();
        void Persist() const;
        void OnFilesChanged();
        void ReloadNow();

        std::filesystem::path SkinsDir;
        std::filesystem::path SettingsFile;
        QString ActiveId;
        QStringList ActiveOverrides;
        /** Watcher targets of the active skin. */
        QStringList ActiveFiles;
        QStringList ActiveDirs;
        /** Digest the active skin was consented with. */
        QString ActiveDigest;
        /** Consented skins: id → content digest. */
        QHash<QString, QString> Consent;
        /** Digest shown in the last consent prompt per id: trust() must match it. */
        QHash<QString, QString> PendingConsent;
        bool bDevMode = false;
        int Revision = 0;
        QFileSystemWatcher Watcher;
        /** Coalesces a burst of change notifications (file + folder, truncate + write) into one reload. */
        QTimer ReloadDebounce;
        QPointer<QQmlEngine> QmlEngine;
        /** Not owned; outlives the manager (Main). */
        SafeUrlInterceptor* UrlGuard = nullptr;
    };
} // namespace unsignedhx
