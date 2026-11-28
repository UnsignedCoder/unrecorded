#include "app/Public/Shell/ExternalUrlGuard.h"

#include <algorithm>
#include <iterator>

#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>

#include "engine/Public/Core/LogCategories.h"

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace unsignedhx {

namespace {
    /** The app's own repository on GitHub (About, release notes, issues). */
    constexpr QLatin1StringView AppRepositoryPath("/UnsignedCoder/unrecorded");

    /** Schemes always guarded, registered or not (and the ones exploit chains used). */
    const QStringList& FixedSchemes() {
        static const QStringList Schemes = {
            QStringLiteral(""), QStringLiteral("http"), QStringLiteral("https"), QStringLiteral("file"), QStringLiteral("ftp"),
            QStringLiteral("ftps"), QStringLiteral("sftp"), QStringLiteral("ssh"), QStringLiteral("telnet"), QStringLiteral("smb"),
            QStringLiteral("nfs"), QStringLiteral("webdav"), QStringLiteral("dav"), QStringLiteral("ldap"), QStringLiteral("ldaps"),
            QStringLiteral("mailto"), QStringLiteral("news"), QStringLiteral("nntp"), QStringLiteral("tel"), QStringLiteral("callto"),
            QStringLiteral("sms"), QStringLiteral("irc"), QStringLiteral("magnet"), QStringLiteral("webcal"), QStringLiteral("git"),
            QStringLiteral("javascript"), QStringLiteral("vbscript"), QStringLiteral("jscript"), QStringLiteral("about"),
            QStringLiteral("data"), QStringLiteral("blob"), QStringLiteral("qrc"), QStringLiteral("image"), QStringLiteral("res"),
            QStringLiteral("mk"), QStringLiteral("its"), QStringLiteral("ms-its"), QStringLiteral("shell"), QStringLiteral("hcp"),
            QStringLiteral("ms-msdt"), QStringLiteral("search-ms"), QStringLiteral("search"), QStringLiteral("ms-search"),
            QStringLiteral("ms-officecmd"), QStringLiteral("ms-word"), QStringLiteral("ms-excel"), QStringLiteral("ms-powerpoint"),
            QStringLiteral("ms-visio"), QStringLiteral("ms-access"), QStringLiteral("ms-project"), QStringLiteral("ms-publisher"),
            QStringLiteral("ms-spd"), QStringLiteral("ms-infopath"), QStringLiteral("ms-settings"), QStringLiteral("ms-appinstaller"),
            QStringLiteral("ms-cxh"), QStringLiteral("ms-cxh-full"), QStringLiteral("ms-officeapp"), QStringLiteral("ms-help"),
            QStringLiteral("ms-photos"), QStringLiteral("ms-calculator"), QStringLiteral("ms-windows-store"),
            QStringLiteral("microsoft-edge"), QStringLiteral("steam"), QStringLiteral("zoommtg"), QStringLiteral("vscode"),
        };
        return Schemes;
    }

#ifdef Q_OS_WIN
    /** Every HKCR key with a "URL Protocol" value: what ShellExecute would launch. */
    QStringList RegisteredUrlProtocols() {
        QStringList Out;
        wchar_t Name[256];
        for (DWORD Index = 0;; ++Index) {
            DWORD Length = static_cast<DWORD>(std::size(Name));
            const LSTATUS Status = RegEnumKeyExW(HKEY_CLASSES_ROOT, Index, Name, &Length, nullptr, nullptr, nullptr, nullptr);
            if (Status == ERROR_NO_MORE_ITEMS) {
                break;
            }
            if (Status != ERROR_SUCCESS || Length == 0 || Name[0] == L'.' || Name[0] == L'*') {
                continue; // file extensions and wildcards are never URL schemes
            }
            if (RegGetValueW(HKEY_CLASSES_ROOT, Name, L"URL Protocol", RRF_RT_ANY, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
                Out << QString::fromWCharArray(Name, static_cast<qsizetype>(Length)).toLower();
            }
        }
        return Out;
    }
#endif
} // namespace

ExternalUrlGuard::ExternalUrlGuard(QObject* Parent) : QObject(Parent) {}

ExternalUrlGuard::~ExternalUrlGuard() {
    for (const QString& Scheme : Guarded) {
        QDesktopServices::unsetUrlHandler(Scheme);
    }
}

bool ExternalUrlGuard::IsAllowedWebUrl(const QUrl& Url) {
    if (!Url.isValid() || Url.scheme() != QStringLiteral("https") || !Url.userInfo().isEmpty()) {
        return false;
    }
    if (Url.port() != -1 && Url.port() != 443) {
        return false;
    }
    const QString Host = Url.host(); // lower-cased (and IDNA-normalised) by QUrl
    if (Host == QStringLiteral("music.youtube.com") || Host == QStringLiteral("www.youtube.com") || Host == QStringLiteral("youtube.com")) {
        return true;
    }
    // The Spotify migration (ADR-0192): the sign-in page, the developer dashboard where the user
    // creates their own app, and the privacy page where the data export is requested. Exact paths.
    if (Host == QStringLiteral("accounts.spotify.com")) {
        return Url.path() == QStringLiteral("/authorize");
    }
    if (Host == QStringLiteral("developer.spotify.com")) {
        return Url.path() == QStringLiteral("/dashboard") && !Url.hasQuery();
    }
    if (Host == QStringLiteral("www.spotify.com")) {
        return Url.path() == QStringLiteral("/account/privacy/") && !Url.hasQuery();
    }
    if (Host == QStringLiteral("github.com")) {
        const QString Path = Url.path();
        return Path.compare(AppRepositoryPath, Qt::CaseInsensitive) == 0
               || Path.startsWith(AppRepositoryPath + QLatin1Char('/'), Qt::CaseInsensitive);
    }
    return false;
}

QStringList ExternalUrlGuard::BaseSchemes() {
    QStringList Schemes = FixedSchemes();
    for (char Letter = 'a'; Letter <= 'z'; ++Letter) {
        Schemes << QString(QLatin1Char(Letter)); // "C:/Windows/x.exe" parses as scheme "c"
    }
    Schemes.removeDuplicates();
    return Schemes;
}

QStringList ExternalUrlGuard::RegisteredSchemes() {
    QStringList Schemes;
#ifdef Q_OS_WIN
    static const QRegularExpression ValidScheme(QStringLiteral("^[a-z][a-z0-9+.-]*$"));
    for (const QString& Scheme : RegisteredUrlProtocols()) {
        if (ValidScheme.match(Scheme).hasMatch()) {
            Schemes << Scheme;
        }
    }
#endif
    Schemes.removeDuplicates();
    return Schemes;
}

QStringList ExternalUrlGuard::SchemesToGuard() {
    QStringList Schemes = BaseSchemes() + RegisteredSchemes();
    Schemes.removeDuplicates();
    return Schemes;
}

void ExternalUrlGuard::AllowLocalFolder(const QString& Path) {
    LocalFolders << QDir::cleanPath(QDir::fromNativeSeparators(Path));
}

bool ExternalUrlGuard::IsAllowed(const QUrl& Url) const {
    if (IsAllowedWebUrl(Url)) {
        return true;
    }
    if (!Url.isLocalFile() || !Url.host().isEmpty() || Url.hasQuery() || Url.hasFragment()) {
        return false;
    }
    const QString Local = Url.toLocalFile();
    if (Local.startsWith(QStringLiteral("//")) || Local.startsWith(QStringLiteral("\\\\"))) {
        return false;
    }
    const QString Clean = QDir::cleanPath(QDir::fromNativeSeparators(Local));
    const QFileInfo Info(Clean);
    if (!Info.isDir() || Info.isSymLink() || Info.isJunction()) {
        return false; // a folder only: opening a file would run it
    }
    return std::ranges::any_of(LocalFolders, [&](const QString& Folder) { return Clean.compare(Folder, Qt::CaseInsensitive) == 0; });
}

int ExternalUrlGuard::Install() {
    return Install(SchemesToGuard());
}

int ExternalUrlGuard::Install(const QStringList& Schemes) {
    for (const QString& Scheme : Schemes) {
        if (Guarded.contains(Scheme)) {
            continue;
        }
        QDesktopServices::setUrlHandler(Scheme, this, "OpenUrl");
        Guarded << Scheme;
    }
    return static_cast<int>(Guarded.size());
}

void ExternalUrlGuard::OpenUrl(const QUrl& Url) {
    if (!IsAllowed(Url)) {
        ++BlockedCount;
        // The scheme only: the rest of a URL can carry tokens or a crafted payload.
        YTM_LOG(LogUI, Warning, "Blocked opening an external URL ({} scheme)", Url.scheme().left(32).toStdString());
        emit blocked(Url);
        return;
    }
    // Called from inside QDesktopServices::openUrl's handler: Qt then uses the system handler.
    QDesktopServices::openUrl(Url);
}

} // namespace unsignedhx
