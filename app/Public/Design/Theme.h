#pragma once
#include <memory>

#include <QColor>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

class QQmlEngine;
class QJSEngine;

namespace unsignedhx {
    /**
     * @brief Design tokens for every QML component (plan 6.4.1): colours, typography,
     *        spacing, radii and motion, loaded from theme JSON.
     *
     * Security (doc §5.3, THEMING_AND_SKINS.md): a theme is data, never code. Only allowlisted
     * token names are read. Colours must parse as #RGB/#RRGGBB/#AARRGGBB, numbers must be in
     * range, the font family must be a plain name. Anything else is rejected and reported,
     * and the token keeps its previous value. No URLs, file paths or expressions are accepted.
     *
     * QML: `Theme.background`, `Theme.spacing.m`, `Theme.font.body`, `Theme.motion.normal`, `Theme.material.blur`, ...
     *
     * @see ThemeManager (6.6) for built-ins, import and the editor.
     */
    class Theme : public QObject {
        Q_OBJECT
        QML_ELEMENT
        QML_SINGLETON

        // --- Colours ---
        Q_PROPERTY(QColor background READ GetBackground NOTIFY changed)
        Q_PROPERTY(QColor surface READ GetSurface NOTIFY changed)
        Q_PROPERTY(QColor surfaceRaised READ GetSurfaceRaised NOTIFY changed)
        Q_PROPERTY(QColor overlay READ GetOverlay NOTIFY changed)
        Q_PROPERTY(QColor textPrimary READ GetTextPrimary NOTIFY changed)
        Q_PROPERTY(QColor textSecondary READ GetTextSecondary NOTIFY changed)
        Q_PROPERTY(QColor textDisabled READ GetTextDisabled NOTIFY changed)
        Q_PROPERTY(QColor accent READ GetAccent NOTIFY changed)
        Q_PROPERTY(QColor accentText READ GetAccentText NOTIFY changed)
        Q_PROPERTY(QColor divider READ GetDivider NOTIFY changed)
        Q_PROPERTY(QColor hover READ GetHover NOTIFY changed)
        Q_PROPERTY(QColor pressed READ GetPressed NOTIFY changed)
        Q_PROPERTY(QColor focus READ GetFocus NOTIFY changed)
        Q_PROPERTY(QColor danger READ GetDanger NOTIFY changed)
        Q_PROPERTY(QColor success READ GetSuccess NOTIFY changed)
        /**
         * The accent on an inverse surface (ADR-0317): text actions on snackbars, which invert the
         * page (`textPrimary` fill, `background` text). Always at least 4.5:1 on `textPrimary`: a
         * theme value that fails is replaced by the accent stepped lighter or darker until it passes.
         */
        Q_PROPERTY(QColor inverseAccent READ GetInverseAccent NOTIFY changed)
        // --- Layered surfaces (ADR-0151): translucent "acrylic" layers, hairlines and shadows ---
        /** The translucent layer over a moving backdrop (visualizer, art): sidebar, player bar, panels. */
        Q_PROPERTY(QColor acrylic READ GetAcrylic NOTIFY changed)
        /** Floating translucent surfaces (menus, toasts, tooltips, dialogs). */
        Q_PROPERTY(QColor acrylicRaised READ GetAcrylicRaised NOTIFY changed)
        /** The 1 px edge highlight that separates layered surfaces (instead of heavy borders). */
        Q_PROPERTY(QColor hairline READ GetHairline NOTIFY changed)
        /** Soft drop-shadow colour for floating surfaces. */
        Q_PROPERTY(QColor shadow READ GetShadow NOTIFY changed)
        /**
         * The base tint drawn once over the visualizer (or cover) backdrop itself, under every page
         * (ADR-0161). Distinct from `acrylic`, which tints a surface layered on top of that base.
         */
        Q_PROPERTY(QColor visualizerAcrylic READ GetVisualizerAcrylic NOTIFY changed)
        /** Tooltip surface: a dark acrylic, more opaque than menus so short text reads over anything. */
        Q_PROPERTY(QColor tooltip READ GetTooltip NOTIFY changed)
        /** Hover time before a tooltip shows, in ms (Settings > Developer, `ui.tooltip_delay_ms`). */
        Q_PROPERTY(int tooltipDelay READ GetTooltipDelay NOTIFY changed)
        // --- Typography / spacing / radii / motion (maps of numbers, see Defaults()) ---
        /** The UI font's family: always a real installed family, never empty (ADR-0303). */
        Q_PROPERTY(QString fontFamily READ GetFontFamily NOTIFY changed)
        Q_PROPERTY(QVariantMap font READ GetFont NOTIFY changed)
        Q_PROPERTY(QVariantMap spacing READ GetSpacing NOTIFY changed)
        Q_PROPERTY(QVariantMap radius READ GetRadius NOTIFY changed)
        /**
         * Durations in ms (ADR-0150): the theme's values times the user's speed setting, all 0 when
         * animation is off (Settings) or Windows "Animation effects" is off. QML reads only these.
         */
        Q_PROPERTY(QVariantMap motion READ GetMotion NOTIFY changed)
        /** Surface material numbers: `blur` (px), `saturation` (0..1), `elevation` (shadow px), ADR-0151. */
        Q_PROPERTY(QVariantMap material READ GetMaterial NOTIFY changed)
        /** The user's animation speed multiplier (Fast 0.6, Normal 1, Relaxed 1.5). */
        Q_PROPERTY(double motionScale READ GetMotionScale NOTIFY changed)
        /** False when the user turned animation off or Windows "Animation effects" is off. */
        Q_PROPERTY(bool animationsEnabled READ IsAnimationsEnabled NOTIFY changed)
        /** Visualizer layer: `opacity` (0..1) and `resolution` (0.1..1, fraction of the window it renders at; lower is softer and cheaper). */
        Q_PROPERTY(QVariantMap visualizer READ GetVisualizer NOTIFY changed)
        /** Name of the loaded theme. */
        Q_PROPERTY(QString name READ GetName NOTIFY changed)
        /** The phone UI (app/qml/mobile, ADR-0280): mobile motion defaults and the theme's `mobile` section apply. */
        Q_PROPERTY(bool mobile READ IsMobile NOTIFY changed)

    public:
        /**
         * @brief Which UI the tokens serve (ADR-0280). The tokens keep their names; only the defaults differ.
         */
        enum class FormFactor {
            /** The desktop shell (app/qml/shell): desktop motion durations, the Windows UI font. */
            Desktop,
            /** The phone shell (app/qml/mobile): Material-range durations (MOBILE_UX.md "Motion"), the system font. */
            Mobile
        };

        /**
         * QML uses create() (the shared Instance()). The constructor is private on purpose: with a
         * public default constructor QML builds its own separate instance and ignores create(),
         * so ThemeManager would restyle an object nobody draws with (found live in 6.6).
         */
        static Theme* create(QQmlEngine* QmlEngine, QJSEngine* JsEngine);
        /** @brief An independent Theme (tests, previews, import validation). */
        static std::unique_ptr<Theme> MakeStandalone();
        /** @brief The process-wide instance (QML's singleton is this one). */
        static Theme& Instance();

        /**
         * @brief Applies a theme document over the current values (it never resets first:
         *        ThemeManager::apply resets, and setColor relies on Load not resetting).
         * @return Human-readable problems with rejected tokens (empty = all accepted).
         */
        QStringList Load(const QJsonObject& Document);
        /** @brief Back to the built-in Default Dark. */
        void Reset();
        /** @brief Every token as a flat JSON object (export, editor). */
        QJsonObject ToJson() const;

        /** @brief Allowlisted colour token names. */
        static const QStringList& ColourTokens();

        /**
         * @brief Windows accessibility settings layered over whatever theme is loaded (9.8):
         *        reduced motion makes every `motion.*` 0; high contrast replaces colour tokens
         *        with the given system colours. Theme loads, resets and exports (ToJson) keep
         *        the theme's own values, so turning the setting off restores them.
         * @param bReducedMotion Windows "Animation effects" is off.
         * @param HighContrastColours Token → system colour; empty = no contrast theme.
         */
        void SetSystemOverrides(bool bReducedMotion, QMap<QString, QColor> HighContrastColours);

        /**
         * @brief The user's motion preference (Settings > Appearance, ADR-0150), layered like the
         *        system overrides: loads, resets and exports keep the theme's own durations.
         * @param Scale Multiplier for every `motion.*` token, clamped to [0.25, 3].
         * @param bEnabled False turns every animation off (all tokens 0).
         */
        void SetUserMotion(double Scale, bool bEnabled);
        /**
         * @brief Picks the defaults for a UI (ADR-0280) and resets to Default Dark with them, so call
         *        it before the saved theme is applied. On Mobile a theme document's top-level
         *        `motion` is ignored (the built-in themes carry desktop durations) and its optional
         *        `mobile.motion` section is read instead, with the same ranges.
         * @param Kind Desktop (the default) or Mobile.
         */
        void SetFormFactor(FormFactor Kind);
        /** @brief The current form factor. */
        FormFactor GetFormFactor() const { return Form; }
        bool IsMobile() const { return Form == FormFactor::Mobile; }

        /**
         * @brief The system's animation scale (Android's ANIMATOR_DURATION_SCALE, MOBILE_UX.md
         *        "Reduced motion"), layered like SetSystemOverrides: 0 turns every token to 0, any
         *        other value multiplies the durations together with the user's speed.
         * @param Scale Clamped to [0, 10]; 1 means no change.
         */
        void SetSystemMotionScale(double Scale);

        /** @brief The multiplier for a speed setting: "fast" 0.6, "relaxed" 1.5, anything else 1. */
        static double SpeedScale(const QString& Speed);

        QColor GetBackground() const { return Colour("background"); }
        QColor GetSurface() const { return Colour("surface"); }
        QColor GetSurfaceRaised() const { return Colour("surfaceRaised"); }
        QColor GetOverlay() const { return Colour("overlay"); }
        QColor GetTextPrimary() const { return Colour("textPrimary"); }
        QColor GetTextSecondary() const { return Colour("textSecondary"); }
        QColor GetTextDisabled() const { return Colour("textDisabled"); }
        QColor GetAccent() const { return Colour("accent"); }
        QColor GetAccentText() const { return Colour("accentText"); }
        QColor GetDivider() const { return Colour("divider"); }
        QColor GetHover() const { return Colour("hover"); }
        QColor GetPressed() const { return Colour("pressed"); }
        QColor GetFocus() const { return Colour("focus"); }
        QColor GetDanger() const { return Colour("danger"); }
        QColor GetSuccess() const { return Colour("success"); }
        /** @brief The inverse accent, checked against `textPrimary` (see the property; ADR-0317). */
        QColor GetInverseAccent() const;
        /**
         * @brief `Colour` itself if it reaches `Ratio` against `Against`, else `Colour` made lighter
         *        or darker (whichever side `Against` leaves room on) until it does. Black or white as
         *        the last resort.
         * @param Colour The wanted colour (an accent).
         * @param Against The opaque surface it is drawn on.
         * @param Ratio The WCAG contrast to reach (4.5 for text).
         */
        static QColor ReadableOn(const QColor& Colour, const QColor& Against, double Ratio = 4.5);
        /** @brief True when a theme's background is dark (light text): picks the light or dark slot (ADR-0316). */
        bool IsDark() const;
        QColor GetAcrylic() const { return Colour("acrylic"); }
        QColor GetAcrylicRaised() const { return Colour("acrylicRaised"); }
        QColor GetHairline() const { return Colour("hairline"); }
        QColor GetShadow() const { return Colour("shadow"); }
        QColor GetVisualizerAcrylic() const { return Colour("visualizerAcrylic"); }
        QColor GetTooltip() const { return Colour("tooltip"); }
        int GetTooltipDelay() const { return TooltipDelayMs; }
        /**
         * @brief The user's tooltip delay (Settings > Developer). Kept across theme loads, like the motion preference.
         * @param Milliseconds Clamped to [0, 3000].
         */
        void SetTooltipDelay(int Milliseconds);
        /**
         * @brief The family the UI draws with: the theme's, or the platform's UI font when the
         *        theme keeps the system font (the phone). Never empty (ADR-0303).
         */
        QString GetFontFamily() const { return FontFamily.isEmpty() ? SystemFontFamily() : FontFamily; }
        /** @brief The theme keeps the platform's UI font (nothing to export as `fontFamily`). */
        bool IsSystemFont() const { return FontFamily.isEmpty(); }
        /**
         * @brief The platform's UI font family: Roboto or the OEM's on Android, Segoe UI on
         *        Windows. Asked of the platform when a GUI application exists, else a safe name.
         * @note An empty QML `font.family` is not "the default": Qt resolves it to the first
         *       family it finds (on Windows the bitmap "MS Sans Serif", which draws "…" and curly
         *       quotes as bars), so the UI must always be given a name (ADR-0303).
         */
        static QString SystemFontFamily();
        QVariantMap GetFont() const { return Font; }
        QVariantMap GetSpacing() const { return Spacing; }
        QVariantMap GetRadius() const { return Radius; }
        QVariantMap GetMotion() const;
        QVariantMap GetMaterial() const { return Material; }
        double GetMotionScale() const { return MotionScale; }
        bool IsAnimationsEnabled() const { return bUserMotionEnabled && !bSystemReducedMotion && SystemMotionScale > 0; }
        QVariantMap GetVisualizer() const { return Visualizer; }
        QString GetName() const { return Name; }

    signals:
        void changed();

    private:
        explicit Theme(QObject* Parent = nullptr);
        /** A colour token: the system's high-contrast colour when one is set, else the theme's. */
        QColor Colour(const char* Key) const {
            const QString Token = QString::fromLatin1(Key);
            return SystemColours.contains(Token) ? SystemColours.value(Token) : Colours.value(Token);
        }

        /** Desktop or Mobile defaults (SetFormFactor). */
        FormFactor Form = FormFactor::Desktop;
        /** Android's animator duration scale (SetSystemMotionScale); 0 = no animation. */
        double SystemMotionScale = 1.0;
        /** Windows "Animation effects" off: GetMotion() returns zeros. */
        bool bSystemReducedMotion = false;
        /** The user's speed multiplier (SetUserMotion). */
        double MotionScale = 1.0;
        /** The user's "Animations" switch (SetUserMotion). */
        bool bUserMotionEnabled = true;
        /** Hover time before a tooltip shows (SetTooltipDelay). */
        int TooltipDelayMs = 700;
        /** High-contrast colours from the system (empty when no contrast theme is on). */
        QMap<QString, QColor> SystemColours;
        QString Name;
        QMap<QString, QColor> Colours;
        /** The theme's font family; empty = the platform's UI font (see GetFontFamily()). */
        QString FontFamily;
        QVariantMap Font;
        QVariantMap Spacing;
        QVariantMap Radius;
        QVariantMap Motion;
        QVariantMap Material;
        /** Visualizer layer numbers (opacity, resolution). */
        QVariantMap Visualizer;
    };
} // namespace unsignedhx
