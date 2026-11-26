#include "app/Public/Design/SkinManager.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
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
} // namespace

bool SafeUrlInterceptor::IsAllowed(const QUrl& Url) const {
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
    for (const QString& Root : AllowedRoots) {
        const QString R = QDir::cleanPath(QDir::fromNativeSeparators(Root)) + QLatin1Char('/');
        if (Clean.startsWith(R, Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

QUrl SafeUrlInterceptor::intercept(const QUrl& Url, const DataType Type) {
    (void)Type;
    if (IsAllowed(Url)) {
        return Url;
    }
    YTM_LOG(LogUI, Warning, "Blocked a QML load ({} URL)", Url.scheme().toStdString());
    return QUrl(QStringLiteral("qrc:/blocked-by-url-interceptor"));
}

QNetworkAccessManager* OfflineQmlNetworkFactory::create(QObject* Parent) {
    return new OfflineNetworkAccessManager(Parent);
}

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
            for (const auto& Id : Store.Get<std::vector<std::string>>("ui.skins.trusted", {})) {
                Trusted << QString::fromStdString(Id);
            }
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
    static const QStringList Names = {QStringLiteral("PlayerBar"), QStringLiteral("Sidebar")};
    return Names;
}

bool SkinManager::IsValidId(const QString& Id) {
    static const QRegularExpression Pattern(QStringLiteral("^[a-z0-9_-]{1,40}$"));
    return Pattern.match(Id).hasMatch();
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
    M.bValid = !M.Overrides.isEmpty();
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
                                  {"trusted", IsTrusted(Id)},
                                  {"problems", M.Problems}});
    }
    return Out;
}

bool SkinManager::IsTrusted(const QString& Id) const {
    return Trusted.contains(Id);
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
    return QUrl(QStringLiteral("qrc:/qt/qml/YtmDesktop/qml/shell/%1.qml").arg(Name));
}

bool SkinManager::activate(const QString& Id) {
    const Manifest M = Read(Id);
    if (!M.bValid) {
        YTM_LOG(LogUI, Warning, "Skin '{}' is not valid", Id.toStdString());
        return false;
    }
    if (!IsTrusted(Id)) {
        emit consentNeeded(Id, M.Name);
        return false;
    }
    ActiveId = Id;
    ActiveOverrides = M.Overrides;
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
    if (!Trusted.contains(Id)) {
        Trusted << Id;
    }
    Persist();
    emit skinsChanged();
    return activate(Id);
}

void SkinManager::deactivate() {
    ActiveId.clear();
    ActiveOverrides.clear();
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
    const QDir Dir(QString::fromStdWString((SkinsDir / ActiveId.toStdWString()).wstring()));
    Watcher.addPath(Dir.absolutePath()); // editors that replace files (save via rename) show up here
    for (const QString& Name : ActiveOverrides) {
        Watcher.addPath(Dir.filePath(Name + QStringLiteral(".qml")));
    }
    Watcher.addPath(Dir.filePath(QStringLiteral("skin.json")));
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
    ActiveOverrides = M.Overrides;
    if (QmlEngine) {
        QmlEngine->clearComponentCache();
    }
    ++Revision;
    Watch(); // renamed files drop out of the watcher: re-add them
    YTM_LOG(LogUI, Info, "Skin '{}' reloaded (revision {})", ActiveId.toStdString(), Revision);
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
    if (!Saved.isEmpty() && IsTrusted(Saved)) {
        activate(Saved); // silently stays built-in if it's no longer valid
    }
}

void SkinManager::Persist() const {
    if (SettingsFile.empty()) {
        return;
    }
    Settings Store;
    (void)Store.Load(SettingsFile);
    std::vector<std::string> Ids;
    for (const QString& Id : Trusted) {
        Ids.push_back(Id.toStdString());
    }
    Store.Set<std::vector<std::string>>("ui.skins.trusted", Ids);
    Store.Set<std::string>("ui.skin", ActiveId.toStdString());
    if (Result<void> Saved = Store.Save(); !Saved) {
        YTM_LOG(LogUI, Warning, "Couldn't save skin settings: {}", Saved.error().ToString());
    }
}

} // namespace unsignedhx
