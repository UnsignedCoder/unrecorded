#include "app/Public/Design/ThemeManager.h"

#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QStyleHints>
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
            // ADR-0315: the light built-in, so Android 11 (no System colours) and the desktop have one.
            {QStringLiteral("daylight"), QStringLiteral(":/qt/qml/YtmDesktop/resources/themes/daylight.json")},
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

    const QString SystemThemeId = QStringLiteral("builtin:system");
    const QString DaylightId = QStringLiteral("builtin:daylight");
    const QString DefaultId = QStringLiteral("builtin:default");
} // namespace

ThemeManager::ThemeManager(Theme& InTheme, std::filesystem::path InThemesDir, std::filesystem::path InSettingsFile, QObject* Parent)
    : QObject(Parent), Target(InTheme), ThemesDir(std::move(InThemesDir)), SettingsFile(std::move(InSettingsFile)) {}

ThemeManager* ThemeManager::create(QQmlEngine*, QJSEngine*) {
    static ThemeManager* Shared = [] {
        auto* M = new ThemeManager(Theme::Instance(), Paths::GetThemesDir(), Paths::GetSettingsFile());
        // The desktop follows Qt's colour scheme (Windows' app mode); the phone's mode comes from
        // MobilePlatform instead (ADR-0316). Unknown counts as dark, our default.
        if (auto* App = qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
            const auto IsDarkScheme = [](const Qt::ColorScheme Scheme) { return Scheme != Qt::ColorScheme::Light; };
            if (!Theme::Instance().IsMobile()) {
                M->bSystemDark = IsDarkScheme(App->styleHints()->colorScheme());
            }
            QObject::connect(App->styleHints(), &QStyleHints::colorSchemeChanged, M, [M, IsDarkScheme](const Qt::ColorScheme Scheme) {
                if (!Theme::Instance().IsMobile()) {
                    M->SetSystemDark(IsDarkScheme(Scheme));
                }
            });
        }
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
        // `surface` is the raised surface (the swatch pickers draw); the preview cards (mobile
        // Themes page) also read the page surface, secondary text and the label on the accent.
        return QVariantMap{{"id", Id},
                           {"name", Preview->GetName()},
                           {"builtin", bBuiltin},
                           {"dark", Preview->IsDark()},
                           {"colors", QVariantMap{{"background", Preview->GetBackground()},
                                                  {"surface", Preview->GetSurfaceRaised()},
                                                  {"pageSurface", Preview->GetSurface()},
                                                  {"accent", Preview->GetAccent()},
                                                  {"accentText", Preview->GetAccentText()},
                                                  {"textPrimary", Preview->GetTextPrimary()},
                                                  {"textSecondary", Preview->GetTextSecondary()}}}};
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

bool ThemeManager::isDark(const QString& Id) const {
    QJsonObject Doc;
    if (!Document(Id, Doc)) {
        return false;
    }
    const std::unique_ptr<Theme> Preview = Theme::MakeStandalone();
    Preview->Load(Doc);
    return Preview->IsDark();
}

bool ThemeManager::choose(const QString& Id) {
    if (!bFollowSystem) {
        return apply(Id);
    }
    QJsonObject Doc;
    if (!Document(Id, Doc)) {
        SetProblems({QStringLiteral("unknown theme")});
        return false;
    }
    // System colours follow the mode themselves: they take the slot of the mode in use now.
    const bool bDarkSlot = Id == SystemThemeId ? bSystemDark : isDark(Id);
    (bDarkSlot ? DarkId : LightId) = Id;
    PersistFollow();
    emit followChanged();
    ApplyFollowed();
    return true;
}

QString ThemeManager::Existing(const QString& Id) const {
    QJsonObject Doc;
    return !Id.isEmpty() && Document(Id, Doc) ? Id : QString();
}

QString ThemeManager::GetLightThemeId() const {
    if (const QString Chosen = Existing(LightId); !Chosen.isEmpty()) {
        return Chosen;
    }
    return SystemDocument.isEmpty() ? DaylightId : SystemThemeId; // Android 12+: the wallpaper's light scheme
}

QString ThemeManager::GetDarkThemeId() const {
    const QString Chosen = Existing(DarkId);
    return Chosen.isEmpty() ? DefaultId : Chosen;
}

void ThemeManager::setFollowSystem(const bool bFollow) {
    if (bFollow == bFollowSystem) {
        return;
    }
    bFollowSystem = bFollow;
    if (bFollow && CurrentId != QLatin1String("edited")) {
        // The theme in use keeps its place: it becomes the slot it belongs to.
        const bool bDarkSlot = CurrentId == SystemThemeId ? bSystemDark : isDark(CurrentId);
        (bDarkSlot ? DarkId : LightId) = CurrentId;
    }
    PersistFollow();
    emit followChanged();
    if (bFollow) {
        ApplyFollowed();
    }
}

void ThemeManager::SetSystemDark(const bool bDark) {
    if (bDark == bSystemDark) {
        return;
    }
    bSystemDark = bDark;
    emit followChanged();
    if (bFollowSystem) {
        ApplyFollowed();
    }
}

void ThemeManager::ApplyFollowed() {
    const QString Wanted = bSystemDark ? GetDarkThemeId() : GetLightThemeId();
    if (Wanted == CurrentId) {
        return;
    }
    if (!apply(Wanted)) {
        apply(DefaultId);
    }
}

void ThemeManager::SetSystemColours(const QJsonObject& Document) {
    if (Document == SystemDocument) {
        return;
    }
    SystemDocument = Document;
    emit themesChanged();
    emit followChanged(); // the default light slot depends on it
    if (CurrentId == SystemThemeId) {
        if (!apply(SystemThemeId)) {
            apply(DefaultId); // offered no more (the system turned it off)
        }
        if (bFollowSystem) {
            ApplyFollowed();
        }
        return;
    }
    RestoreSaved(); // started before the palette was known: the saved choice may be this theme
    if (bFollowSystem) {
        ApplyFollowed(); // System colours may now be the light slot's default
    }
}

void ThemeManager::RestoreSaved() {
    if (SettingsFile.empty()) {
        return;
    }
    Settings Store;
    if (!Store.Load(SettingsFile)) {
        return;
    }
    bFollowSystem = Store.Get<bool>("ui.theme_follow_system", false);
    LightId = QString::fromStdString(Store.Get<std::string>("ui.theme_light", "")).left(80);
    DarkId = QString::fromStdString(Store.Get<std::string>("ui.theme_dark", "")).left(80);
    emit followChanged();
    if (bFollowSystem) {
        ApplyFollowed(); // a slot naming a theme that is gone falls back to the slot's default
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

void ThemeManager::PersistFollow() const {
    if (SettingsFile.empty()) {
        return;
    }
    Settings Store;
    (void)Store.Load(SettingsFile);
    Store.Set<bool>("ui.theme_follow_system", bFollowSystem);
    Store.Set<std::string>("ui.theme_light", LightId.toStdString());
    Store.Set<std::string>("ui.theme_dark", DarkId.toStdString());
    if (Result<void> Saved = Store.Save(); !Saved) {
        YTM_LOG(LogUI, Warning, "Couldn't save the theme choice: {}", Saved.error().ToString());
    }
}

void ThemeManager::SetProblems(QStringList NewProblems) {
    Problems = std::move(NewProblems);
    emit problemsChanged();
}

} // namespace unsignedhx
