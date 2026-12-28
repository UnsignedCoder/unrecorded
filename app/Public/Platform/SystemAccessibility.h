#pragma once
#include <QColor>
#include <QMap>
#include <QString>

namespace unsignedhx {

    /**
     * @brief The operating system's accessibility preferences that change how the app draws
     *        (plan 9.8): "Show animations in Windows" and high-contrast themes.
     */
    struct SystemAccessibilitySettings {
        /** Animations are turned off (Settings > Accessibility > Visual effects > Animation effects). */
        bool bReducedMotion = false;
        /** A high-contrast (contrast theme) is active. */
        bool bHighContrast = false;
        /** Theme colour token → system colour, filled when bHighContrast (from GetSysColor). */
        QMap<QString, QColor> HighContrastColours;
    };

    /**
     * @brief Reads the current preferences. Cheap (a few SystemParametersInfo calls); call it
     *        again after WM_SETTINGCHANGE / WM_SYSCOLORCHANGE.
     * @note Off Windows it returns the defaults (no reduction, no high contrast).
     */
    SystemAccessibilitySettings QuerySystemAccessibility();

    /**
     * @brief Theme colour token -> system colour for a contrast theme (from GetSysColor), one
     *        entry for every Theme::ColourTokens() token. QuerySystemAccessibility uses it when
     *        a contrast theme is on.
     * @note Off Windows it returns an empty map.
     */
    QMap<QString, QColor> HighContrastPalette();

} // namespace unsignedhx
