#pragma once
#include <filesystem>

#include <QFileSystemWatcher>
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
     * - allows `file:` only for local paths (no host, no `//`/`\\` UNC form) under the allowed
     *   roots (the app folder, the skins folder);
     * - refuses everything else (http, https, ftp, UNC, files elsewhere).
     */
    class SafeUrlInterceptor final : public QQmlAbstractUrlInterceptor {
    public:
        explicit SafeUrlInterceptor(QStringList InAllowedRoots) : AllowedRoots(std::move(InAllowedRoots)) {}
        QUrl intercept(const QUrl& Url, DataType Type) override;
        /** @brief The decision alone (tests). */
        bool IsAllowed(const QUrl& Url) const;

    private:
        /** Absolute, cleaned folder paths with a trailing '/'. */
        QStringList AllowedRoots;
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
     * - a skin runs only after the user accepted the "skins are code" warning for it (remembered
     *   in settings `ui.skins.trusted`);
     * - QML has no network (OfflineQmlNetworkFactory) and no file APIs;
     * - edits to the active skin's files reload it live (watcher → clearComponentCache → revision++).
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

    signals:
        void skinsChanged();
        void activeChanged();
        /** The user must accept the "skins are code" warning first. */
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
            bool bValid = false;
        };
        Manifest Read(const QString& Id) const;
        bool IsTrusted(const QString& Id) const;
        void Watch();
        void Persist() const;
        void OnFilesChanged();
        void ReloadNow();

        std::filesystem::path SkinsDir;
        std::filesystem::path SettingsFile;
        QString ActiveId;
        QStringList ActiveOverrides;
        QStringList Trusted;
        int Revision = 0;
        QFileSystemWatcher Watcher;
        /** Coalesces a burst of change notifications (file + folder, truncate + write) into one reload. */
        QTimer ReloadDebounce;
        QPointer<QQmlEngine> QmlEngine;
    };
} // namespace unsignedhx
