#include "app/Public/Design/SkinManager.h"

#include <algorithm>
#include <map>

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutexLocker>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QQmlEngine>
#include <QRegularExpression>
#include <QTimer>

#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/Settings.h"

namespace unsignedhx {

namespace {
    /** A network access manager that refuses everything except local, in-binary resources. */
    class OfflineNetworkAccessManager final : public QNetworkAccessManager {
    public:
        using QNetworkAccessManager::QNetworkAccessManager;

    protected:
        QNetworkReply* createRequest(Operation Op, const QNetworkRequest& Request, QIODevice* Data) override {
            const QString Scheme = Request.url().scheme();
            if (Scheme == QStringLiteral("qrc") || Scheme == QStringLiteral("data")) {
                return QNetworkAccessManager::createRequest(Op, Request, Data);
            }
            YTM_LOG(LogUI, Warning, "Blocked a QML network request ({} URL)", Scheme.toStdString());
            // An unsupported scheme makes Qt fail the request immediately, without touching the network.
            QNetworkRequest Refused(Request);
            Refused.setUrl(QUrl(QStringLiteral("blocked:")));
            return QNetworkAccessManager::createRequest(Op, Refused, nullptr);
        }
    };

    constexpr qint64 MaxManifestBytes = 16 * 1024;
    constexpr qint64 MaxQmldirBytes = 64 * 1024;
    /** A skin is a handful of QML files and images; anything bigger is refused (and stays cheap to hash). */
    constexpr int MaxSkinFiles = 256;
    constexpr qint64 MaxSkinBytes = 16 * 1024 * 1024;

    /** Suffixes of files that are, or launch, native code. A skin never needs one. */
    bool IsNativeSuffix(const QString& Suffix) {
        static const QStringList Native = {
            QStringLiteral("dll"), QStringLiteral("exe"), QStringLiteral("so"),  QStringLiteral("dylib"), QStringLiteral("pyd"),
            QStringLiteral("node"), QStringLiteral("ocx"), QStringLiteral("cpl"), QStringLiteral("scr"),  QStringLiteral("sys"),
            QStringLiteral("drv"), QStringLiteral("com"), QStringLiteral("msi"), QStringLiteral("msix"), QStringLiteral("appx"),
            QStringLiteral("bat"), QStringLiteral("cmd"), QStringLiteral("ps1"), QStringLiteral("vbs"),  QStringLiteral("wsf"),
            QStringLiteral("hta"), QStringLiteral("lnk"), QStringLiteral("url"), QStringLiteral("jar"),  QStringLiteral("bundle"),
        };
        return Native.contains(Suffix.toLower());
    }

    /** PE ("MZ"), ELF and Mach-O headers: a renamed library is still a library. */
    bool HasExecutableHeader(const QByteArray& Bytes) {
        if (Bytes.startsWith("MZ") || Bytes.startsWith("\x7f" "ELF")) {
            return true;
        }
        static const QList<QByteArray> MachO = {QByteArray("\xfe\xed\xfa\xce", 4), QByteArray("\xfe\xed\xfa\xcf", 4), QByteArray("\xce\xfa\xed\xfe", 4),
                                                QByteArray("\xcf\xfa\xed\xfe", 4), QByteArray("\xca\xfe\xba\xbe", 4)};
        return std::ranges::any_of(MachO, [&](const QByteArray& Magic) { return Bytes.startsWith(Magic); });
    }

    /** Cleaned absolute folder path with a trailing '/', or "" for "". */
    QString AsRoot(const QString& Path) {
        if (Path.isEmpty()) {
            return {};
        }
        return QDir::cleanPath(QDir::fromNativeSeparators(Path)) + QLatin1Char('/');
    }
} // namespace

// --- SafeUrlInterceptor ---

SafeUrlInterceptor::SafeUrlInterceptor(QStringList InAllowedRoots, const QString& InSkinsRoot) : SkinsRoot(AsRoot(InSkinsRoot)) {
    for (const QString& Root : InAllowedRoots) {
        AllowedRoots << AsRoot(Root);
    }
}

void SafeUrlInterceptor::SetActiveSkinDir(const QString& Dir) {
    QMutexLocker Lock(&Mutex);
    ActiveSkinDir = AsRoot(Dir);
}

bool SafeUrlInterceptor::IsAllowed(const QUrl& Url, const DataType Type) const {
    const QString Scheme = Url.scheme().toLower();
    if (Scheme == QStringLiteral("qrc") || Scheme == QStringLiteral("image") || Scheme == QStringLiteral("data")) {
        return true;
    }
    if (Scheme != QStringLiteral("file") || !Url.host().isEmpty()) {
        return false; // remote schemes, and file://host/... (a UNC path on Windows)
    }
    const QString Local = Url.toLocalFile();
    if (Local.startsWith(QStringLiteral("//")) || Local.startsWith(QStringLiteral("\\\\"))) {
        return false;
    }
    const QString Clean = QDir::cleanPath(QDir::fromNativeSeparators(Local));
    // "C:/x/Sidebar.qml:hidden" is an NTFS alternate data stream: content the skin hash never saw.
    if (Clean.indexOf(QLatin1Char(':'), 2) != -1) {
        return false;
    }
    if (!SkinsRoot.isEmpty() && (Clean + QLatin1Char('/')).startsWith(SkinsRoot, Qt::CaseInsensitive)) {
        QString Active;
        {
            QMutexLocker Lock(&Mutex);
            Active = ActiveSkinDir;
        }
        if (Active.isEmpty() || !Clean.startsWith(Active, Qt::CaseInsensitive)) {
            return false; // another (unvetted) skin, or the skins folder itself
        }
        if (Type == QmldirFile) {
            QFile File(Clean);
            if (File.open(QIODevice::ReadOnly) && SkinManager::QmldirLoadsNativeCode(File.read(MaxQmldirBytes))) {
                return false; // checked at activation too; this closes a swap after the scan
            }
        }
        return true;
    }
    for (const QString& Root : AllowedRoots) {
        if (Clean.startsWith(Root, Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

QUrl SafeUrlInterceptor::intercept(const QUrl& Url, const DataType Type) {
    if (Url.isEmpty() || IsAllowed(Url, Type)) {
        return Url; // an empty URL (a cleared `source:`) loads nothing
    }
    YTM_LOG(LogUI, Warning, "Blocked a QML load ({} URL)", Url.scheme().toStdString());
    return QUrl(QStringLiteral("qrc:/blocked-by-url-interceptor"));
}

QNetworkAccessManager* OfflineQmlNetworkFactory::create(QObject* Parent) {
    return new OfflineNetworkAccessManager(Parent);
}

// --- SkinManager ---

SkinManager::SkinManager(std::filesystem::path InSkinsDir, std::filesystem::path InSettingsFile, QObject* Parent)
    : QObject(Parent), SkinsDir(std::move(InSkinsDir)), SettingsFile(std::move(InSettingsFile)) {
    connect(&Watcher, &QFileSystemWatcher::fileChanged, this, &SkinManager::OnFilesChanged);
    connect(&Watcher, &QFileSystemWatcher::directoryChanged, this, &SkinManager::OnFilesChanged);
    ReloadDebounce.setSingleShot(true);
    ReloadDebounce.setInterval(150);
    connect(&ReloadDebounce, &QTimer::timeout, this, &SkinManager::ReloadNow);
    if (!SettingsFile.empty()) {
        Settings Store;
        if (Store.Load(SettingsFile)) {
            // The pre-M6 "ui.skins.trusted" list (names only) is deliberately ignored: consent
            // without a content digest isn't consent to what's on disk now.
            for (const auto& [Id, Digest] : Store.Get<std::map<std::string, std::string>>("ui.skins.consent", {})) {
                Consent.insert(QString::fromStdString(Id), QString::fromStdString(Digest));
            }
            bDevMode = Store.Get<bool>("ui.skins.devMode", false);
        }
    }
}

SkinManager* SkinManager::create(QQmlEngine* QmlEngine, QJSEngine*) {
    static SkinManager* Shared = [] {
        auto* M = new SkinManager(Paths::GetSkinsDir(), Paths::GetSettingsFile());
        return M;
    }();
    if (QmlEngine) {
        Shared->SetEngine(QmlEngine);
    }
    QQmlEngine::setObjectOwnership(Shared, QQmlEngine::CppOwnership);
    return Shared;
}

const QStringList& SkinManager::OverridableComponents() {
    static const QStringList Names = {QStringLiteral("PlayerBar"), QStringLiteral("Sidebar"), QStringLiteral("LyricsView"), QStringLiteral("ShareCard"),
                                      QStringLiteral("VisualizerBackground")};
    return Names;
}

bool SkinManager::IsValidId(const QString& Id) {
    static const QRegularExpression Pattern(QStringLiteral("^[a-z0-9_-]{1,40}$"));
    return Pattern.match(Id).hasMatch();
}

bool SkinManager::QmldirLoadsNativeCode(const QByteArray& Text) {
    for (const QByteArray& RawLine : Text.split('\n')) {
        const QList<QByteArray> Words = RawLine.simplified().split(' ');
        if (Words.isEmpty() || Words[0].isEmpty() || Words[0].startsWith('#')) {
            continue;
        }
        const QByteArray First = Words[0].toLower();
        // plugin/optional plugin: LoadLibrary; classname/linktarget: a C++ plugin backs the
        // module; prefer: redirects the module's files to another location.
        if (First == "plugin" || First == "classname" || First == "linktarget" || First == "prefer") {
            return true;
        }
        if (First == "optional" && Words.size() > 1 && Words[1].toLower() == "plugin") {
            return true;
        }
    }
    return false;
}

SkinManager::Inspection SkinManager::InspectFolder(const QString& Dir) {
    Inspection Out;
    const QString Root = QDir::cleanPath(QDir::fromNativeSeparators(Dir));
    Out.Dirs << Root;
    // Sorted by relative path so the digest doesn't depend on directory enumeration order.
    std::map<QString, QString> FilesByRelative;
    QDirIterator It(Root, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (It.hasNext()) {
        It.next();
        const QFileInfo Info = It.fileInfo();
        const QString Relative = QDir(Root).relativeFilePath(Info.filePath());
        if (Info.isSymLink() || Info.isJunction() || Info.isShortcut()) {
            Out.Problems << QStringLiteral("%1 is a link (not allowed in a skin)").arg(Relative.left(80));
            continue;
        }
        if (Info.isDir()) {
            Out.Dirs << Info.absoluteFilePath();
            continue;
        }
        if (IsNativeSuffix(Info.suffix())) {
            Out.Problems << QStringLiteral("%1 is native code (not allowed in a skin)").arg(Relative.left(80));
            continue;
        }
        // V-01: compiled shaders go straight to the GPU driver. Skins use the app's own (the
        // visualizer and lyrics shaders in qrc); they don't bring their own.
        if (Info.suffix().compare(QLatin1String("qsb"), Qt::CaseInsensitive) == 0) {
            Out.Problems << QStringLiteral("%1 is a compiled shader (not allowed in a skin)").arg(Relative.left(80));
            continue;
        }
        FilesByRelative.emplace(Relative, Info.absoluteFilePath());
        if (static_cast<int>(FilesByRelative.size()) > MaxSkinFiles) {
            Out.Problems << QStringLiteral("the skin has more than %1 files").arg(MaxSkinFiles);
            return Out;
        }
    }
    QCryptographicHash Hash(QCryptographicHash::Sha256);
    qint64 Total = 0;
    for (const auto& [Relative, Absolute] : FilesByRelative) {
        QFile File(Absolute);
        if (!File.open(QIODevice::ReadOnly)) {
            Out.Problems << QStringLiteral("%1 can't be read").arg(Relative.left(80));
            continue;
        }
        Total += File.size();
        if (Total > MaxSkinBytes) {
            Out.Problems << QStringLiteral("the skin is larger than 16 MB");
            return Out;
        }
        const QByteArray Bytes = File.read(MaxSkinBytes);
        if (HasExecutableHeader(Bytes)) {
            Out.Problems << QStringLiteral("%1 is native code (not allowed in a skin)").arg(Relative.left(80));
        }
        if (QFileInfo(Relative).fileName().compare(QStringLiteral("qmldir"), Qt::CaseInsensitive) == 0
            && (Bytes.size() > MaxQmldirBytes || QmldirLoadsNativeCode(Bytes))) {
            Out.Problems << QStringLiteral("%1 loads a native plugin (not allowed in a skin)").arg(Relative.left(80));
        }
        // Path, size, bytes: unambiguous framing, so (a, "bc") and (ab, "c") hash differently.
        const QByteArray Path = Relative.toUtf8();
        const qint64 Size = Bytes.size();
        Hash.addData(Path);
        Hash.addData(QByteArrayView("\0", 1));
        Hash.addData(QByteArrayView(reinterpret_cast<const char*>(&Size), sizeof(Size)));
        Hash.addData(Bytes);
        Out.Files << Absolute;
    }
    Out.Digest = QString::fromLatin1(Hash.result().toHex());
    return Out;
}

void SkinManager::HardenEngine(QQmlEngine& Engine, const QString& AppDir) {
    const QString App = AsRoot(AppDir);
    QStringList Kept;
    for (const QString& Path : Engine.importPathList()) {
        const bool bResource = Path.startsWith(QStringLiteral("qrc:")) || Path.startsWith(QLatin1Char(':'));
        const QString Clean = AsRoot(Path);
        if (bResource || Clean.startsWith(App, Qt::CaseInsensitive)) {
            Kept << Path;
        } else {
            YTM_LOG(LogUI, Info, "QML import path dropped (outside the app folder): {}", Path.toStdString());
        }
    }
    Engine.setImportPathList(Kept);
    // "." = next to the module's own qmldir, which is where windeployqt puts every QML plugin.
    // No QML_PLUGIN_PATH and no Qt build prefix (C:/dev/Qt/... may be creatable by any user).
    Engine.setPluginPathList({QStringLiteral(".")});
}

SkinManager::Manifest SkinManager::Read(const QString& Id) const {
    Manifest M;
    M.Id = Id;
    if (!IsValidId(Id)) {
        M.Problems << QStringLiteral("folder name must be lower-case letters, digits, '-' or '_'");
        return M;
    }
    const QDir Dir(QString::fromStdWString((SkinsDir / Id.toStdWString()).wstring()));
    QFile File(Dir.filePath(QStringLiteral("skin.json")));
    if (!File.open(QIODevice::ReadOnly)) {
        M.Problems << QStringLiteral("skin.json is missing");
        return M;
    }
    if (File.size() > MaxManifestBytes) {
        M.Problems << QStringLiteral("skin.json is larger than 16 KB");
        return M;
    }
    QJsonParseError Error{};
    const QJsonDocument Doc = QJsonDocument::fromJson(File.read(MaxManifestBytes + 1), &Error);
    if (Error.error != QJsonParseError::NoError || !Doc.isObject()) {
        M.Problems << QStringLiteral("skin.json is not a JSON object");
        return M;
    }
    const QJsonObject J = Doc.object();
    M.Name = J.value("name").toString(Id).left(64);
    M.Author = J.value("author").toString().left(64);
    M.Version = J.value("version").toString().left(16);
    for (const QJsonValue& V : J.value("overrides").toArray()) {
        const QString Name = V.toString();
        if (!OverridableComponents().contains(Name)) {
            M.Problems << QStringLiteral("'%1' can't be overridden").arg(Name.left(40));
        } else if (!QFile::exists(Dir.filePath(Name + QStringLiteral(".qml")))) {
            M.Problems << QStringLiteral("%1.qml is missing").arg(Name);
        } else {
            M.Overrides << Name;
        }
    }
    Inspection Scan = InspectFolder(Dir.absolutePath());
    M.Digest = Scan.Digest;
    M.Files = std::move(Scan.Files);
    M.Dirs = std::move(Scan.Dirs);
    // Native code anywhere in the folder disqualifies the whole skin, whatever it overrides.
    M.bValid = !M.Overrides.isEmpty() && Scan.Problems.isEmpty();
    M.Problems << Scan.Problems;
    if (!M.bValid && M.Problems.isEmpty()) {
        M.Problems << QStringLiteral("the skin overrides nothing");
    }
    return M;
}

QVariantList SkinManager::GetSkins() const {
    QVariantList Out;
    const QDir Dir(QString::fromStdWString(SkinsDir.wstring()));
    for (const QString& Id : Dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        const Manifest M = Read(Id);
        Out.push_back(QVariantMap{{"id", M.Id},
                                  {"name", M.Name.isEmpty() ? Id : M.Name},
                                  {"author", M.Author},
                                  {"version", M.Version},
                                  {"overrides", M.Overrides},
                                  {"valid", M.bValid},
                                  {"trusted", IsConsented(Id, M.Digest)},
                                  {"changed", Consent.contains(Id) && !IsConsented(Id, M.Digest)},
                                  {"problems", M.Problems}});
    }
    return Out;
}

bool SkinManager::IsConsented(const QString& Id, const QString& Digest) const {
    const auto Found = Consent.constFind(Id);
    return Found != Consent.constEnd() && !Digest.isEmpty() && *Found == Digest;
}

void SkinManager::AskConsent(const Manifest& M) {
    PendingConsent.insert(M.Id, M.Digest);
    emit consentNeeded(M.Id, M.Name);
}

void SkinManager::SetUrlInterceptor(SafeUrlInterceptor* InGuard) {
    UrlGuard = InGuard;
    SyncInterceptor();
}

void SkinManager::SyncInterceptor() {
    if (!UrlGuard) {
        return;
    }
    UrlGuard->SetActiveSkinDir(ActiveId.isEmpty() ? QString() : QString::fromStdWString((SkinsDir / ActiveId.toStdWString()).wstring()));
}

QUrl SkinManager::componentUrl(const QString& Name) const {
    if (!ActiveId.isEmpty() && ActiveOverrides.contains(Name)) {
        QUrl File = QUrl::fromLocalFile(QString::fromStdWString((SkinsDir / ActiveId.toStdWString() / (Name + QStringLiteral(".qml")).toStdWString()).wstring()));
        File.setQuery(QStringLiteral("rev=%1").arg(Revision)); // a new URL per reload: Loaders re-create
        return File;
    }
    if (!OverridableComponents().contains(Name)) {
        return {};
    }
    // Shell components live in qml/shell, the lyrics surfaces (8.4, 8.5) in qml/lyrics, the
    // visualizer background (UI polish 2026-11-27) in qml/visualizer.
    const bool bLyrics = Name == QLatin1String("LyricsView") || Name == QLatin1String("ShareCard");
    const bool bVisualizer = Name == QLatin1String("VisualizerBackground");
    const QString Folder = bLyrics ? QStringLiteral("lyrics") : bVisualizer ? QStringLiteral("visualizer") : QStringLiteral("shell");
    return QUrl(QStringLiteral("qrc:/qt/qml/YtmDesktop/qml/%1/%2.qml").arg(Folder, Name));
}

bool SkinManager::activate(const QString& Id) {
    const Manifest M = Read(Id);
    if (!M.bValid) {
        YTM_LOG(LogUI, Warning, "Skin '{}' is not valid", Id.toStdString());
        return false;
    }
    if (!IsConsented(Id, M.Digest)) {
        if (Consent.contains(Id)) {
            YTM_LOG(LogUI, Warning, "Skin '{}' changed since it was trusted; asking again", Id.toStdString());
        }
        AskConsent(M);
        return false;
    }
    ActiveId = Id;
    ActiveOverrides = M.Overrides;
    ActiveFiles = M.Files;
    ActiveDirs = M.Dirs;
    ActiveDigest = M.Digest;
    SyncInterceptor();
    if (QmlEngine) {
        QmlEngine->clearComponentCache();
    }
    ++Revision;
    Watch();
    Persist();
    YTM_LOG(LogUI, Info, "Skin '{}' active ({} override(s))", Id.toStdString(), M.Overrides.size());
    emit activeChanged();
    return true;
}

bool SkinManager::trust(const QString& Id) {
    if (!IsValidId(Id)) {
        return false;
    }
    const Manifest M = Read(Id);
    if (!M.bValid) {
        return false;
    }
    // The user accepted the prompt for the content it was shown for. If the folder changed
    // while the dialog was open, that consent doesn't cover the new files: ask again.
    if (const auto Pending = PendingConsent.constFind(Id); Pending != PendingConsent.constEnd() && *Pending != M.Digest) {
        YTM_LOG(LogUI, Warning, "Skin '{}' changed while its consent prompt was open; asking again", Id.toStdString());
        AskConsent(M);
        return false;
    }
    PendingConsent.remove(Id);
    Consent.insert(Id, M.Digest);
    Persist();
    emit skinsChanged();
    return activate(Id);
}

void SkinManager::deactivate() {
    ActiveId.clear();
    ActiveOverrides.clear();
    ActiveFiles.clear();
    ActiveDirs.clear();
    ActiveDigest.clear();
    SyncInterceptor();
    if (!Watcher.files().isEmpty()) {
        Watcher.removePaths(Watcher.files());
    }
    if (!Watcher.directories().isEmpty()) {
        Watcher.removePaths(Watcher.directories());
    }
    ++Revision;
    Persist();
    emit activeChanged();
}

void SkinManager::rescan() {
    emit skinsChanged();
}

QUrl SkinManager::folderUrl() const {
    std::error_code Ec;
    std::filesystem::create_directories(SkinsDir, Ec);
    return QUrl::fromLocalFile(QString::fromStdWString(SkinsDir.wstring()));
}

void SkinManager::Watch() {
    if (!Watcher.files().isEmpty()) {
        Watcher.removePaths(Watcher.files());
    }
    if (!Watcher.directories().isEmpty()) {
        Watcher.removePaths(Watcher.directories());
    }
    // Every folder (editors that save via rename show up there, new files too) and every file:
    // any change anywhere in the skin changes its digest.
    if (!ActiveDirs.isEmpty()) {
        Watcher.addPaths(ActiveDirs);
    }
    if (!ActiveFiles.isEmpty()) {
        Watcher.addPaths(ActiveFiles);
    }
}

void SkinManager::OnFilesChanged() {
    if (!ActiveId.isEmpty()) {
        ReloadDebounce.start(); // restarts: one reload once the editor has finished saving
    }
}

void SkinManager::ReloadNow() {
    if (ActiveId.isEmpty()) {
        return;
    }
    const Manifest M = Read(ActiveId);
    if (!M.bValid) {
        YTM_LOG(LogUI, Warning, "Active skin '{}' became invalid; back to the built-in look", ActiveId.toStdString());
        deactivate();
        return;
    }
    if (M.Digest == ActiveDigest) {
        Watch(); // a touch or a no-op save: nothing new to run
        return;
    }
    if (!bDevMode) {
        // New code on disk that the user never agreed to: stop running the skin and ask.
        YTM_LOG(LogUI, Warning, "Active skin '{}' changed on disk; back to the built-in look until it is trusted again", ActiveId.toStdString());
        deactivate();
        AskConsent(M);
        return;
    }
    Consent.insert(ActiveId, M.Digest); // developer mode: the developer is the author of the change
    ActiveDigest = M.Digest;
    ActiveOverrides = M.Overrides;
    ActiveFiles = M.Files;
    ActiveDirs = M.Dirs;
    Persist();
    if (QmlEngine) {
        QmlEngine->clearComponentCache();
    }
    ++Revision;
    Watch(); // renamed files drop out of the watcher: re-add them
    YTM_LOG(LogUI, Info, "Skin '{}' reloaded (revision {}, developer mode)", ActiveId.toStdString(), Revision);
    emit activeChanged();
    emit reloaded();
}

void SkinManager::RestoreSaved() {
    if (SettingsFile.empty()) {
        return;
    }
    Settings Store;
    if (!Store.Load(SettingsFile)) {
        return;
    }
    const QString Saved = QString::fromStdString(Store.Get<std::string>("ui.skin", ""));
    if (Saved.isEmpty() || !Consent.contains(Saved)) {
        return;
    }
    const Manifest M = Read(Saved);
    if (!IsConsented(Saved, M.Digest)) {
        // Changed while the app was closed: stay built-in; "Use" asks for consent again.
        YTM_LOG(LogUI, Warning, "Saved skin '{}' changed since it was trusted; using the built-in look", Saved.toStdString());
        return;
    }
    activate(Saved); // silently stays built-in if it's no longer valid
}

void SkinManager::Persist() const {
    if (SettingsFile.empty()) {
        return;
    }
    Settings Store;
    (void)Store.Load(SettingsFile);
    std::map<std::string, std::string> Stored;
    for (auto It = Consent.constBegin(); It != Consent.constEnd(); ++It) {
        Stored.emplace(It.key().toStdString(), It.value().toStdString());
    }
    Store.Set<std::map<std::string, std::string>>("ui.skins.consent", Stored);
    Store.Set<std::vector<std::string>>("ui.skins.trusted", {}); // pre-M6 name-only consent: cleared
    Store.Set<std::string>("ui.skin", ActiveId.toStdString());
    if (Result<void> Saved = Store.Save(); !Saved) {
        YTM_LOG(LogUI, Warning, "Couldn't save skin settings: {}", Saved.error().ToString());
    }
}

} // namespace unsignedhx
