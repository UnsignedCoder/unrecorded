#include "app/Public/Design/ThemeManager.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QQmlEngine>
#include <QRegularExpression>

#include "app/Public/Design/Theme.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/Settings.h"

namespace unsignedhx {

namespace {
    constexpr qint64 MaxThemeBytes = 64 * 1024;
    const QString BuiltinPrefix = QStringLiteral("builtin:");
    const QString UserPrefix = QStringLiteral("user:");
    const QString Extension = QStringLiteral(".ytmtheme");

    /** Built-in themes: id → resource path (Default Dark is Theme::Reset, no file). */
    const QList<QPair<QString, QString>>& Builtins() {
        static const QList<QPair<QString, QString>> List = {
            {QStringLiteral("default"), QString()},
            {QStringLiteral("amoled"), QStringLiteral(":/qt/qml/YtmDesktop/resources/themes/amoled.json")},
            {QStringLiteral("nord"), QStringLiteral(":/qt/qml/YtmDesktop/resources/themes/nord.json")},
            {QStringLiteral("catppuccin_mocha"), QStringLiteral(":/qt/qml/YtmDesktop/resources/themes/catppuccin_mocha.json")},
        };
        return List;
    }

    bool ReadJsonObject(const QString& Path, QJsonObject& Out, QString& Error) {
        QFile File(Path);
        if (!File.open(QIODevice::ReadOnly)) {
            Error = QStringLiteral("can't open the file");
            return false;
        }
        if (File.size() > MaxThemeBytes) {
            Error = QStringLiteral("theme files are limited to 64 KB");
            return false;
        }
        QJsonParseError Parse{};
        const QJsonDocument Doc = QJsonDocument::fromJson(File.read(MaxThemeBytes + 1), &Parse);
        if (Parse.error != QJsonParseError::NoError || !Doc.isObject()) {
            Error = QStringLiteral("not a valid theme (JSON object expected)");
            return false;
        }
        Out = Doc.object();
        return true;
    }
} // namespace

ThemeManager::ThemeManager(Theme& InTheme, std::filesystem::path InThemesDir, std::filesystem::path InSettingsFile, QObject* Parent)
    : QObject(Parent), Target(InTheme), ThemesDir(std::move(InThemesDir)), SettingsFile(std::move(InSettingsFile)) {}

ThemeManager* ThemeManager::create(QQmlEngine*, QJSEngine*) {
    static ThemeManager* Shared = [] {
        auto* M = new ThemeManager(Theme::Instance(), Paths::GetThemesDir(), Paths::GetSettingsFile());
        M->RestoreSaved();
        return M;
    }();
    QQmlEngine::setObjectOwnership(Shared, QQmlEngine::CppOwnership);
    return Shared;
}

QString ThemeManager::Slug(const QString& Name) {
    QString Out = Name.toLower();
    Out.replace(QRegularExpression(QStringLiteral("[^a-z0-9]+")), QStringLiteral("-"));
    Out.remove(QRegularExpression(QStringLiteral("^-+|-+$")));
    // Trim again after the cut: it can end on a '-', and that stem fails the Slug(Stem) == Stem
    // check, so a saved theme was written but never listed or applied.
    Out = Out.left(40);
    Out.remove(QRegularExpression(QStringLiteral("-+$")));
    return Out.isEmpty() ? QStringLiteral("theme") : Out;
}

bool ThemeManager::Document(const QString& Id, QJsonObject& Out) const {
    if (Id == BuiltinPrefix + QStringLiteral("system")) {
        Out = SystemDocument;
        return !SystemDocument.isEmpty();
    }
    if (Id.startsWith(BuiltinPrefix)) {
        const QString Key = Id.mid(BuiltinPrefix.size());
        for (const auto& [BuiltinId, Path] : Builtins()) {
            if (BuiltinId == Key) {
                QString Error;
                Out = {};
                return Path.isEmpty() || ReadJsonObject(Path, Out, Error);
            }
        }
        return false;
    }
    if (Id.startsWith(UserPrefix)) {
        const QString Stem = Id.mid(UserPrefix.size());
        if (Slug(Stem) != Stem) {
            return false; // ids are slugs: nothing like "../" can reach the filesystem
        }
        QString Error;
        return ReadJsonObject(QString::fromStdWString((ThemesDir / (Stem + Extension).toStdWString()).wstring()), Out, Error);
    }
    return false;
}

QVariantList ThemeManager::GetThemes() const {
    QVariantList Out;
    const auto Describe = [](const QString& Id, const QJsonObject& Doc, bool bBuiltin) {
        const std::unique_ptr<Theme> Preview = Theme::MakeStandalone();
        Preview->Load(Doc);
        return QVariantMap{{"id", Id},
                           {"name", Preview->GetName()},
                           {"builtin", bBuiltin},
                           {"colors", QVariantMap{{"background", Preview->GetBackground()},
                                                  {"surface", Preview->GetSurfaceRaised()},
                                                  {"accent", Preview->GetAccent()},
                                                  {"textPrimary", Preview->GetTextPrimary()}}}};
    };
    for (const auto& [BuiltinId, Path] : Builtins()) {
        QJsonObject Doc;
        if (Document(BuiltinPrefix + BuiltinId, Doc)) {
            Out.push_back(Describe(BuiltinPrefix + BuiltinId, Doc, true));
        }
        if (BuiltinId == QLatin1String("default") && !SystemDocument.isEmpty()) {
            Out.push_back(Describe(BuiltinPrefix + QStringLiteral("system"), SystemDocument, true)); // second: not the default (ADR-0263)
        }
    }
    const QDir Dir(QString::fromStdWString(ThemesDir.wstring()));
    for (const QString& File : Dir.entryList({QStringLiteral("*") + Extension}, QDir::Files, QDir::Name)) {
        const QString Stem = File.left(File.size() - Extension.size());
        QJsonObject Doc;
        if (Slug(Stem) == Stem && Document(UserPrefix + Stem, Doc)) {
            Out.push_back(Describe(UserPrefix + Stem, Doc, false));
        }
    }
    return Out;
}

bool ThemeManager::apply(const QString& Id) {
    QJsonObject Doc;
    if (!Document(Id, Doc)) {
        SetProblems({QStringLiteral("unknown theme")});
        return false;
    }
    Target.Reset();
    SetProblems(Target.Load(Doc));
    CurrentId = Id;
    emit currentChanged();
    Persist();
    return true;
}

QString ThemeManager::importTheme(const QUrl& File) {
    if (!File.isLocalFile()) {
        SetProblems({QStringLiteral("only local files can be imported")});
        return {};
    }
    QJsonObject In;
    QString Error;
    if (!ReadJsonObject(File.toLocalFile(), In, Error)) {
        SetProblems({Error});
        return {};
    }
    // Validate through the allowlist, then store only what survived.
    const std::unique_ptr<Theme> Validated = Theme::MakeStandalone();
    QStringList Rejected = Validated->Load(In);
    const QString Stem = Slug(Validated->GetName());
    std::error_code Ec;
    std::filesystem::create_directories(ThemesDir, Ec);
    QFile Out(QString::fromStdWString((ThemesDir / (Stem + Extension).toStdWString()).wstring()));
    if (!Out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        SetProblems({QStringLiteral("couldn't save the theme")});
        return {};
    }
    Out.write(QJsonDocument(Validated->ToJson()).toJson());
    Out.close();
    YTM_LOG(LogUI, Info, "Imported theme '{}' ({} token(s) rejected)", Stem.toStdString(), Rejected.size());
    emit themesChanged();
    apply(UserPrefix + Stem);
    SetProblems(Rejected);
    return UserPrefix + Stem;
}

bool ThemeManager::setColor(const QString& Token, const QString& Hex) {
    const QStringList Rejected = Target.Load(QJsonObject{{"colors", QJsonObject{{Token, Hex}}}});
    SetProblems(Rejected);
    if (!Rejected.isEmpty()) {
        return false;
    }
    CurrentId = QStringLiteral("edited");
    emit currentChanged();
    return true;
}

QString ThemeManager::saveAs(const QString& Name) {
    const QString Clean = Name.trimmed().left(64);
    if (Clean.isEmpty()) {
        SetProblems({QStringLiteral("give the theme a name")});
        return {};
    }
    QJsonObject Doc = Target.ToJson();
    Doc.insert("name", Clean);
    const QString Stem = Slug(Clean);
    std::error_code Ec;
    std::filesystem::create_directories(ThemesDir, Ec);
    QFile Out(QString::fromStdWString((ThemesDir / (Stem + Extension).toStdWString()).wstring()));
    if (!Out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        SetProblems({QStringLiteral("couldn't save the theme")});
        return {};
    }
    Out.write(QJsonDocument(Doc).toJson());
    Out.close();
    emit themesChanged();
    apply(UserPrefix + Stem);
    return UserPrefix + Stem;
}

bool ThemeManager::remove(const QString& Id) {
    if (!Id.startsWith(UserPrefix) || Slug(Id.mid(UserPrefix.size())) != Id.mid(UserPrefix.size())) {
        return false;
    }
    std::error_code Ec;
    const bool bRemoved = std::filesystem::remove(ThemesDir / (Id.mid(UserPrefix.size()) + Extension).toStdWString(), Ec);
    if (bRemoved) {
        emit themesChanged();
        if (CurrentId == Id) {
            apply(QStringLiteral("builtin:default"));
        }
    }
    return bRemoved;
}

QString ThemeManager::exportCurrent() const {
    return QString::fromUtf8(QJsonDocument(Target.ToJson()).toJson());
}

QStringList ThemeManager::colorTokens() const {
    return Theme::ColourTokens();
}

QString ThemeManager::colorOf(const QString& Token) const {
    return Target.ToJson().value("colors").toObject().value(Token).toString();
}

void ThemeManager::SetSystemColours(const QJsonObject& Document) {
    if (Document == SystemDocument) {
        return;
    }
    SystemDocument = Document;
    emit themesChanged();
    const QString SystemId = BuiltinPrefix + QStringLiteral("system");
    if (CurrentId == SystemId) {
        if (!apply(SystemId)) {
            apply(QStringLiteral("builtin:default")); // offered no more (the system turned it off)
        }
        return;
    }
    RestoreSaved(); // started before the palette was known: the saved choice may be this theme
}

void ThemeManager::RestoreSaved() {
    if (SettingsFile.empty()) {
        return;
    }
    Settings Store;
    if (!Store.Load(SettingsFile)) {
        return;
    }
    const QString Saved = QString::fromStdString(Store.Get<std::string>("ui.theme", "builtin:default"));
    if (Saved == BuiltinPrefix + QStringLiteral("system") && SystemDocument.isEmpty()) {
        return; // the palette isn't known yet (or not on this device): keep the choice for SetSystemColours
    }
    if (Saved != CurrentId && !apply(Saved)) {
        apply(QStringLiteral("builtin:default"));
    }
}

void ThemeManager::Persist() const {
    if (SettingsFile.empty()) {
        return;
    }
    Settings Store;
    (void)Store.Load(SettingsFile); // missing file = defaults
    Store.Set<std::string>("ui.theme", CurrentId.toStdString());
    if (Result<void> Saved = Store.Save(); !Saved) {
        YTM_LOG(LogUI, Warning, "Couldn't save the theme choice: {}", Saved.error().ToString());
    }
}

void ThemeManager::SetProblems(QStringList NewProblems) {
    Problems = std::move(NewProblems);
    emit problemsChanged();
}

} // namespace unsignedhx
