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
     * QML: `Theme.background`, `Theme.spacing.m`, `Theme.font.body`, `Theme.motion.normal`, ...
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
        // --- Typography / spacing / radii / motion (maps of numbers, see Defaults()) ---
        Q_PROPERTY(QString fontFamily READ GetFontFamily NOTIFY changed)
        Q_PROPERTY(QVariantMap font READ GetFont NOTIFY changed)
        Q_PROPERTY(QVariantMap spacing READ GetSpacing NOTIFY changed)
        Q_PROPERTY(QVariantMap radius READ GetRadius NOTIFY changed)
        Q_PROPERTY(QVariantMap motion READ GetMotion NOTIFY changed)
        /** Name of the loaded theme. */
        Q_PROPERTY(QString name READ GetName NOTIFY changed)

    public:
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
         * @brief Applies a theme document over the defaults.
         * @return Human-readable problems with rejected tokens (empty = all accepted).
         */
        QStringList Load(const QJsonObject& Document);
        /** @brief Back to the built-in Default Dark. */
        void Reset();
        /** @brief Every token as a flat JSON object (export, editor). */
        QJsonObject ToJson() const;

        /** @brief Allowlisted colour token names. */
        static const QStringList& ColourTokens();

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
        QString GetFontFamily() const { return FontFamily; }
        QVariantMap GetFont() const { return Font; }
        QVariantMap GetSpacing() const { return Spacing; }
        QVariantMap GetRadius() const { return Radius; }
        QVariantMap GetMotion() const { return Motion; }
        QString GetName() const { return Name; }

    signals:
        void changed();

    private:
        explicit Theme(QObject* Parent = nullptr);
        QColor Colour(const char* Key) const { return Colours.value(QString::fromLatin1(Key)); }

        QString Name;
        QMap<QString, QColor> Colours;
        QString FontFamily;
        QVariantMap Font;
        QVariantMap Spacing;
        QVariantMap Radius;
        QVariantMap Motion;
    };
} // namespace unsignedhx
