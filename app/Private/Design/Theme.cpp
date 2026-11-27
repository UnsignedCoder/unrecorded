#include "app/Public/Design/Theme.h"

#include <QJsonValue>
#include <QQmlEngine>
#include <QRegularExpression>

#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

namespace {
    /** Numeric token groups: name → (key → [min, max]). Values outside are rejected. */
    struct Range {
        double Min;
        double Max;
    };
    const QMap<QString, QMap<QString, Range>>& NumericGroups() {
        static const QMap<QString, QMap<QString, Range>> Groups = {
            {"font", {{"caption", {9, 24}}, {"body", {10, 28}}, {"title", {12, 40}}, {"headline", {16, 64}}, {"display", {20, 96}}}},
            {"spacing", {{"xs", {0, 16}}, {"s", {0, 24}}, {"m", {0, 32}}, {"l", {0, 48}}, {"xl", {0, 64}}, {"xxl", {0, 96}}}},
            {"radius", {{"s", {0, 32}}, {"m", {0, 48}}, {"l", {0, 64}}, {"pill", {0, 999}}}},
            {"motion", {{"fast", {0, 1000}}, {"normal", {0, 2000}}, {"slow", {0, 4000}}}},
            {"visualizer", {{"opacity", {0, 1}}, {"resolution", {0.1, 1}}}},
        };
        return Groups;
    }

    /** #RGB, #RRGGBB or #AARRGGBB only: no names, no functions, nothing else. */
    bool ParseColour(const QJsonValue& Value, QColor& Out) {
        static const QRegularExpression Hex(QStringLiteral("^#([0-9a-fA-F]{3}|[0-9a-fA-F]{6}|[0-9a-fA-F]{8})$"));
        if (!Value.isString() || !Hex.match(Value.toString()).hasMatch()) {
            return false;
        }
        Out = QColor(Value.toString());
        return Out.isValid();
    }
} // namespace

Theme::Theme(QObject* Parent) : QObject(Parent) {
    Reset();
}

std::unique_ptr<Theme> Theme::MakeStandalone() {
    return std::unique_ptr<Theme>(new Theme());
}

Theme& Theme::Instance() {
    static Theme* Shared = new Theme(); // lives for the process; QML must not delete it
    return *Shared;
}

Theme* Theme::create(QQmlEngine*, QJSEngine*) {
    Theme& Shared = Instance();
    QQmlEngine::setObjectOwnership(&Shared, QQmlEngine::CppOwnership);
    return &Shared;
}

const QStringList& Theme::ColourTokens() {
    static const QStringList Tokens = {"background", "surface", "surfaceRaised", "overlay", "textPrimary", "textSecondary", "textDisabled", "accent",
                                       "accentText", "divider",    "hover",         "pressed", "focus",       "danger",        "success",
                                       "visualizerAcrylic"};
    return Tokens;
}

void Theme::Reset() {
    // Default Dark: our own palette (no YouTube branding colours).
    Name = QStringLiteral("Default Dark");
    Colours = {
        {"background", QColor("#0e0e10")},   {"surface", QColor("#17171a")},      {"surfaceRaised", QColor("#212126")},
        {"overlay", QColor("#cc000000")},    {"textPrimary", QColor("#f4f4f5")},  {"textSecondary", QColor("#a1a1aa")},
        {"textDisabled", QColor("#5c5c66")}, {"accent", QColor("#e8445a")},       {"accentText", QColor("#ffffff")},
        {"divider", QColor("#26ffffff")},    {"hover", QColor("#14ffffff")},      {"pressed", QColor("#24ffffff")},
        {"focus", QColor("#7aa2ff")},        {"danger", QColor("#f2545b")},       {"success", QColor("#3fb950")},
        // 70% near-black over the visualizer: text keeps its contrast, the music shows through.
        {"visualizerAcrylic", QColor("#b3070709")},
    };
    // Windows 11's own variable UI font (ADR-0019); Segoe UI as the fallback on Windows 10.
    FontFamily = QStringLiteral("Segoe UI Variable Text");
    Font = {{"caption", 12}, {"body", 14}, {"title", 16}, {"headline", 24}, {"display", 32}};
    Spacing = {{"xs", 4}, {"s", 8}, {"m", 12}, {"l", 16}, {"xl", 24}, {"xxl", 32}};
    Radius = {{"s", 4}, {"m", 8}, {"l", 12}, {"pill", 999}};
    Motion = {{"fast", 120}, {"normal", 200}, {"slow", 320}};
    Visualizer = {{"opacity", 1.0}, {"resolution", 0.25}};
    emit changed();
}

QStringList Theme::Load(const QJsonObject& Document) {
    QStringList Problems;
    if (const QJsonValue N = Document.value("name"); N.isString() && N.toString().size() <= 64) {
        Name = N.toString();
    }
    const QJsonObject InColours = Document.value("colors").toObject();
    for (auto It = InColours.begin(); It != InColours.end(); ++It) {
        QColor Parsed;
        if (!ColourTokens().contains(It.key())) {
            Problems << QStringLiteral("unknown colour token '%1' ignored").arg(It.key().left(40));
        } else if (!ParseColour(It.value(), Parsed)) {
            Problems << QStringLiteral("colour '%1' must be #RGB, #RRGGBB or #AARRGGBB").arg(It.key());
        } else {
            Colours[It.key()] = Parsed;
        }
    }
    if (const QJsonValue Family = Document.value("fontFamily"); !Family.isUndefined()) {
        // A plain family name: letters, digits, spaces, hyphens. No paths or URLs (fonts are never loaded from themes).
        static const QRegularExpression Plain(QStringLiteral("^[A-Za-z0-9 \\-]{1,48}$"));
        if (Family.isString() && Plain.match(Family.toString()).hasMatch()) {
            FontFamily = Family.toString();
        } else {
            Problems << QStringLiteral("fontFamily must be a plain font name");
        }
    }
    QMap<QString, QVariantMap*> Targets = {{"font", &Font}, {"spacing", &Spacing}, {"radius", &Radius}, {"motion", &Motion}, {"visualizer", &Visualizer}};
    for (auto Group = NumericGroups().begin(); Group != NumericGroups().end(); ++Group) {
        const QJsonObject In = Document.value(Group.key()).toObject();
        for (auto It = In.begin(); It != In.end(); ++It) {
            const auto Allowed = Group.value().find(It.key());
            if (Allowed == Group.value().end()) {
                Problems << QStringLiteral("unknown %1 token '%2' ignored").arg(Group.key(), It.key().left(40));
            } else if (!It.value().isDouble() || It.value().toDouble() < Allowed->Min || It.value().toDouble() > Allowed->Max) {
                Problems << QStringLiteral("%1.%2 must be a number from %3 to %4").arg(Group.key(), It.key()).arg(Allowed->Min).arg(Allowed->Max);
            } else {
                Targets[Group.key()]->insert(It.key(), It.value().toDouble());
            }
        }
    }
    for (auto It = Document.begin(); It != Document.end(); ++It) {
        static const QStringList Known = {"name", "colors", "fontFamily", "font", "spacing", "radius", "motion", "visualizer", "version", "author"};
        if (!Known.contains(It.key())) {
            Problems << QStringLiteral("unknown section '%1' ignored").arg(It.key().left(40));
        }
    }
    emit changed();
    return Problems;
}

void Theme::SetSystemOverrides(const bool bReducedMotion, QMap<QString, QColor> HighContrastColours) {
    bSystemReducedMotion = bReducedMotion;
    SystemColours = std::move(HighContrastColours);
    emit changed();
}

QVariantMap Theme::GetMotion() const {
    if (!bSystemReducedMotion) {
        return Motion;
    }
    QVariantMap Still;
    for (auto It = Motion.begin(); It != Motion.end(); ++It) {
        Still.insert(It.key(), 0);
    }
    return Still;
}

QJsonObject Theme::ToJson() const {
    QJsonObject C;
    for (auto It = Colours.begin(); It != Colours.end(); ++It) {
        C.insert(It.key(), It.value().alpha() == 255 ? It.value().name(QColor::HexRgb) : It.value().name(QColor::HexArgb));
    }
    return {{"name", Name},
            {"colors", C},
            {"fontFamily", FontFamily},
            {"font", QJsonObject::fromVariantMap(Font)},
            {"spacing", QJsonObject::fromVariantMap(Spacing)},
            {"radius", QJsonObject::fromVariantMap(Radius)},
            {"motion", QJsonObject::fromVariantMap(Motion)},
            {"visualizer", QJsonObject::fromVariantMap(Visualizer)}};
}

} // namespace unsignedhx
