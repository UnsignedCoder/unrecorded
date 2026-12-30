#include "app/Public/Design/Theme.h"

#include <algorithm>
#include <cmath>

#include <QFontDatabase>
#include <QGuiApplication>
#include <QJsonValue>
#include <QQmlEngine>
#include <QRegularExpression>

#include "app/Public/Design/DynamicColourTheme.h"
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
            // ADR-0150: one token per kind of motion; QML never writes a duration of its own.
            {"motion",
             {{"fast", {0, 1000}},
              {"normal", {0, 2000}},
              {"slow", {0, 4000}},
              {"page", {0, 1000}},
              {"panel", {0, 1000}},
              {"list", {0, 1000}},
              {"shimmer", {0, 6000}},
              {"spinner", {0, 4000}},
              {"ambient", {0, 120000}},
              {"splash", {0, 3000}}}},
            // ADR-0151: surface materials (a blur is drawn once per backdrop, never per row).
            {"material", {{"blur", {0, 64}}, {"saturation", {0, 1}}, {"elevation", {0, 32}}}},
            // ADR-0161: the visualizer layer (its softness is the low-resolution upscale, not material.blur).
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
                                       "acrylic",    "acrylicRaised", "hairline", "shadow",        "visualizerAcrylic", "tooltip",
                                       "inverseAccent"};
    return Tokens;
}

void Theme::Reset() {
    // Default Dark: our own palette (no YouTube branding colours). Labels on the accent are the
    // background colour: white on #e8445a is 3.9:1, under WCAG AA's 4.5:1 for 14 px button text;
    // near-black is 5.0:1, like the bundled themes' dark accentText (review batch 4).
    Name = QStringLiteral("Default Dark");
    Colours = {
        {"background", QColor("#0e0e10")},   {"surface", QColor("#17171a")},      {"surfaceRaised", QColor("#212126")},
        {"overlay", QColor("#cc000000")},    {"textPrimary", QColor("#f4f4f5")},  {"textSecondary", QColor("#a1a1aa")},
        {"textDisabled", QColor("#5c5c66")}, {"accent", QColor("#e8445a")},       {"accentText", QColor("#0e0e10")},
        {"divider", QColor("#26ffffff")},    {"hover", QColor("#14ffffff")},      {"pressed", QColor("#24ffffff")},
        {"focus", QColor("#7aa2ff")},        {"danger", QColor("#f2545b")},       {"success", QColor("#3fb950")},
        // Layered surfaces (ADR-0151): the background at 78 % over moving backdrops, the raised
        // colour at 92 % for floating surfaces, a faint white edge and a soft black shadow.
        {"acrylic", QColor("#c70e0e10")},    {"acrylicRaised", QColor("#eb212126")}, {"hairline", QColor("#1affffff")},
        {"shadow", QColor("#73000000")},
        // ADR-0161: the base tint over the visualizer itself, under every page (70 % near-black:
        // text keeps its contrast, the music shows through). `acrylic` surfaces sit on top of it.
        {"visualizerAcrylic", QColor("#b3070709")},
        // Tooltips: near-black acrylic at 92 % with the hairline edge and shadow, so they read
        // over artwork and white controls alike (UI polish 2026-11-27).
        {"tooltip", QColor("#eb0b0b0d")},
        // ADR-0317: snackbar actions sit on the inverse surface (textPrimary): the brand red,
        // deepened to 5.5:1 on #f4f4f5 (the accent itself is 3.5:1 there).
        {"inverseAccent", QColor("#c2183a")},
    };
    // Windows 11's own variable UI font (ADR-0019); Segoe UI as the fallback on Windows 10. The
    // phone keeps the system UI font (Roboto or the OEM's, MOBILE_UX.md): empty here, resolved to
    // the platform's family name by GetFontFamily() (ADR-0303).
    FontFamily = Form == FormFactor::Mobile ? QString() : QStringLiteral("Segoe UI Variable Text");
    Font = {{"caption", 12}, {"body", 14}, {"title", 16}, {"headline", 24}, {"display", 32}};
    Spacing = {{"xs", 4}, {"s", 8}, {"m", 12}, {"l", 16}, {"xl", 24}, {"xxl", 32}};
    Radius = {{"s", 4}, {"m", 8}, {"l", 12}, {"pill", 999}};
    // Quick and interruptible (ADR-0150): nothing the user waits on takes more than a third of a second.
    Motion = {{"fast", 120},    {"normal", 200},  {"slow", 320},      {"page", 220},     {"panel", 260},
              {"list", 180},    {"shimmer", 1300}, {"spinner", 900}, {"ambient", 48000}, {"splash", 1200}};
    if (Form == FormFactor::Mobile) {
        // Material 3's duration ranges (MOBILE_UX.md "Motion", ADR-0280): a phone's moves cover
        // more of the screen than a desktop's, so they get a little more time.
        Motion.insert("fast", 100);
        Motion.insert("normal", 250);
        Motion.insert("slow", 400);
        Motion.insert("page", 300);
        Motion.insert("panel", 350);
        Motion.insert("list", 200);
    }
    Material = {{"blur", 48}, {"saturation", 0.35}, {"elevation", 8}};
    Visualizer = {{"opacity", 1.0}, {"resolution", 0.25}};
    emit changed();
}

QString Theme::SystemFontFamily() {
    if (qobject_cast<QGuiApplication*>(QCoreApplication::instance()) != nullptr) {
        if (const QString Family = QFontDatabase::systemFont(QFontDatabase::GeneralFont).family(); !Family.isEmpty()) {
            return Family;
        }
        if (const QString Family = QGuiApplication::font().family(); !Family.isEmpty()) {
            return Family;
        }
    }
#if defined(Q_OS_ANDROID)
    return QStringLiteral("Roboto");
#else
    return QStringLiteral("Segoe UI");
#endif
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
    QMap<QString, QVariantMap*> Targets = {{"font", &Font},     {"spacing", &Spacing},   {"radius", &Radius},
                                           {"motion", &Motion}, {"material", &Material}, {"visualizer", &Visualizer}};
    // On the phone the top-level motion is the desktop's (every built-in theme carries desktop
    // durations); a theme tunes the phone in its `mobile` section instead (ADR-0280).
    const QJsonObject MobileSection = Document.value("mobile").toObject();
    for (auto It = MobileSection.begin(); It != MobileSection.end(); ++It) {
        if (It.key() != QLatin1String("motion")) {
            Problems << QStringLiteral("unknown mobile token group '%1' ignored").arg(It.key().left(40));
        }
    }
    for (auto Group = NumericGroups().begin(); Group != NumericGroups().end(); ++Group) {
        const bool bMobileMotion = Form == FormFactor::Mobile && Group.key() == QLatin1String("motion");
        const QJsonObject In = bMobileMotion ? MobileSection.value("motion").toObject() : Document.value(Group.key()).toObject();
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
        static const QStringList Known = {"name",   "colors",   "fontFamily", "font",    "spacing", "radius",
                                          "motion", "material", "visualizer", "version", "author", "mobile"};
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

void Theme::SetFormFactor(const FormFactor Kind) {
    Form = Kind;
    Reset();
}

void Theme::SetSystemMotionScale(const double Scale) {
    const double Clamped = std::clamp(Scale, 0.0, 10.0);
    if (Clamped == SystemMotionScale) {
        return;
    }
    SystemMotionScale = Clamped;
    emit changed();
}

void Theme::SetUserMotion(const double Scale, const bool bEnabled) {
    const double Clamped = std::clamp(Scale, 0.25, 3.0);
    if (Clamped == MotionScale && bEnabled == bUserMotionEnabled) {
        return;
    }
    MotionScale = Clamped;
    bUserMotionEnabled = bEnabled;
    emit changed();
}

void Theme::SetTooltipDelay(const int Milliseconds) {
    const int Clamped = std::clamp(Milliseconds, 0, 3000);
    if (Clamped == TooltipDelayMs) {
        return;
    }
    TooltipDelayMs = Clamped;
    emit changed();
}

double Theme::SpeedScale(const QString& Speed) {
    if (Speed == QLatin1String("fast")) {
        return 0.6;
    }
    if (Speed == QLatin1String("relaxed")) {
        return 1.5;
    }
    return 1.0;
}

QColor Theme::ReadableOn(const QColor& Colour, const QColor& Against, const double Ratio) {
    const QColor Opaque = Colour.alpha() == 255 ? Colour : QColor(Colour.red(), Colour.green(), Colour.blue());
    if (DynamicColourTheme::Contrast(Opaque, Against) >= Ratio) {
        return Opaque;
    }
    // Step the lightness away from the surface, keeping hue and saturation (the colour stays
    // recognisably the accent): down on a light surface, up on a dark one.
    const bool bDarker = DynamicColourTheme::Contrast(Against, QColor(Qt::black)) >= DynamicColourTheme::Contrast(Against, QColor(Qt::white));
    float Hue = 0, Saturation = 0, Lightness = 0, Alpha = 0;
    Opaque.getHslF(&Hue, &Saturation, &Lightness, &Alpha);
    for (int Step = 1; Step <= 100; ++Step) {
        const float L = std::clamp(Lightness + (bDarker ? -0.01f : 0.01f) * static_cast<float>(Step), 0.0f, 1.0f);
        const QColor Candidate = QColor::fromHslF(Hue, Saturation, L);
        if (DynamicColourTheme::Contrast(Candidate, Against) >= Ratio) {
            return Candidate;
        }
    }
    return bDarker ? QColor(Qt::black) : QColor(Qt::white);
}

QColor Theme::GetInverseAccent() const {
    // Snackbars fill with textPrimary: that is the surface the action is read on.
    QColor Surface = GetTextPrimary();
    Surface.setAlpha(255);
    return ReadableOn(Colour("inverseAccent"), Surface);
}

bool Theme::IsDark() const {
    QColor Background = GetBackground();
    Background.setAlpha(255);
    return DynamicColourTheme::Contrast(Background, QColor(Qt::white)) > DynamicColourTheme::Contrast(Background, QColor(Qt::black));
}

QVariantMap Theme::GetMotion() const {
    // Whole milliseconds: QML animations take ints, and 0 must stay exactly 0 (components test `> 0`).
    const bool bStill = !IsAnimationsEnabled();
    QVariantMap Out;
    for (auto It = Motion.begin(); It != Motion.end(); ++It) {
        Out.insert(It.key(), bStill ? 0 : static_cast<int>(std::lround(It.value().toDouble() * MotionScale * SystemMotionScale)));
    }
    return Out;
}

QJsonObject Theme::ToJson() const {
    QJsonObject C;
    for (auto It = Colours.begin(); It != Colours.end(); ++It) {
        C.insert(It.key(), It.value().alpha() == 255 ? It.value().name(QColor::HexRgb) : It.value().name(QColor::HexArgb));
    }
    QJsonObject Out{{"name", Name},
                    {"colors", C},
                    {"font", QJsonObject::fromVariantMap(Font)},
                    {"spacing", QJsonObject::fromVariantMap(Spacing)},
                    {"radius", QJsonObject::fromVariantMap(Radius)},
                    {"material", QJsonObject::fromVariantMap(Material)},
                    {"visualizer", QJsonObject::fromVariantMap(Visualizer)}};
    if (!FontFamily.isEmpty()) {
        Out.insert("fontFamily", FontFamily); // the phone's empty "system font" isn't a valid name to import
    }
    // A theme exported on the phone keeps its durations where the phone reads them, so the
    // desktop doesn't take phone values for its own (ADR-0280).
    if (Form == FormFactor::Mobile) {
        Out.insert("mobile", QJsonObject{{"motion", QJsonObject::fromVariantMap(Motion)}});
    } else {
        Out.insert("motion", QJsonObject::fromVariantMap(Motion));
    }
    return Out;
}

} // namespace unsignedhx
