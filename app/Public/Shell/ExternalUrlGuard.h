#pragma once
#include <QObject>
#include <QStringList>
#include <QUrl>

namespace unsignedhx {
    /**
     * @brief Gate in front of every "open this externally" call (`Qt.openUrlExternally` from our
     *        QML and from skins, `QDesktopServices::openUrl` from C++). M6 security pass.
     *
     * Without it, skin QML could hand any URL to ShellExecute: `ms-msdt:` (Follina,
     * CVE-2022-30190), `search-ms:` / `search:` (remote "search results" that run files),
     * `file://host/share/x.exe` (UNC: NTLM leak and remote execution), `C:/Windows/...exe`
     * (Qt parses the drive letter as a scheme), `ms-officecmd:`, `ms-appinstaller:` and so on.
     *
     * Qt only lets an application replace the handler **per scheme**
     * (QDesktopServices::setUrlHandler), so Install() registers this guard for:
     * - a fixed list of common and known-abused schemes, `""` and every single letter
     *   (drive letters);
     * - on Windows, every scheme registered as a URL protocol (HKCR keys with a
     *   `URL Protocol` value) at startup, which is the set ShellExecute could launch.
     *
     * Allowed through to the system: `https` to music.youtube.com, www.youtube.com, youtube.com,
     * the app's own GitHub repository pages, and three exact Spotify pages for the migration
     * (ADR-0192): `accounts.spotify.com/authorize` (the sign-in, query allowed),
     * `developer.spotify.com/dashboard` and `www.spotify.com/account/privacy/` (no query); plus
     * exact local folders registered with AllowLocalFolder() (the skins folder, for "Open skins folder"). Everything else is logged
     * at Warning and dropped.
     *
     * @note A URL protocol registered by another program after startup isn't guarded until the
     *       next start (documented residual risk, docs/SECURITY.md).
     */
    class ExternalUrlGuard final : public QObject {
        Q_OBJECT

    public:
        explicit ExternalUrlGuard(QObject* Parent = nullptr);
        /** Unregisters every handler it installed. */
        ~ExternalUrlGuard() override;

        /** @brief The https allowlist alone (no local folders). */
        static bool IsAllowedWebUrl(const QUrl& Url);
        /** @brief The schemes Install() takes over (fixed list + registry). */
        static QStringList SchemesToGuard();
        /** @brief The fixed list, `""` and every single letter: no registry access, cheap. */
        static QStringList BaseSchemes();
        /**
         * @brief Every scheme registered as a URL protocol on this machine (Windows: HKCR keys with
         *        a `URL Protocol` value). Reads only the registry, so it may run on a worker
         *        thread: startup reads it there while the window comes up (ADR-0210).
         */
        static QStringList RegisteredSchemes();

        /** @brief Lets exactly this folder be opened (in Explorer). Not its files or subfolders. */
        void AllowLocalFolder(const QString& Path);
        /** @brief The full decision: web allowlist or an allowed local folder. */
        bool IsAllowed(const QUrl& Url) const;
        /**
         * @brief Registers the guard as the handler of every scheme in SchemesToGuard().
         * @return The number of schemes guarded.
         */
        int Install();
        /**
         * @brief Registers the guard for Schemes (GUI thread); schemes already guarded are skipped,
         *        so startup installs BaseSchemes() first and RegisteredSchemes() before any QML that
         *        can open a link exists.
         * @return The number of schemes guarded in all.
         */
        int Install(const QStringList& Schemes);
        /** @brief URLs refused so far (tests, diagnostics). */
        int GetBlockedCount() const { return BlockedCount; }

    public slots:
        /** Called by QDesktopServices::openUrl for a guarded scheme. */
        void OpenUrl(const QUrl& Url);

    signals:
        /** A URL was refused. */
        void blocked(const QUrl& url);

    private:
        /** Schemes this guard is registered for (to unregister them). */
        QStringList Guarded;
        /** Cleaned absolute folders that may be opened. */
        QStringList LocalFolders;
        int BlockedCount = 0;
    };
} // namespace unsignedhx
