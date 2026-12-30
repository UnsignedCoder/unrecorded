#pragma once
#include <QColor>
#include <QJsonObject>
#include <QMap>
#include <QString>

namespace unsignedhx {
    /**
     * @brief The "System colours" theme (ADR-0263, ADR-0282): Android 12+'s wallpaper palette
     *        (Material You dynamic colour) mapped onto our colour tokens.
     *
     * Android gives five tonal palettes (`system_accent1/2/3_*`, `system_neutral1/2_*`), each
     * with the tones 0, 10, 50, 100, 200 ... 900, 1000 (0 is white, 1000 black). The JNI layer
     * reads them once and hands them over as a Palette; this class maps them onto the token
     * roles for a dark or a light scheme and makes every text pairing pass WCAG AA (4.5:1),
     * stepping the accent tone if the wallpaper's own doesn't. The result is an ordinary theme
     * document: Theme::Load validates it like any user theme.
     *
     * On the desktop there is no system palette. TonesFromSeed() builds an approximate one
     * from a single colour (CIELAB lightness steps, not Android's CAM16 tones) so the mapping
     * can be tested and previewed (`ytm-mobile-preview --seed`).
     *
     * @see docs/ui/MOBILE_UX.md "Brand and themes on mobile", ThemeManager::SetSystemColours
     */
    class DynamicColourTheme {
    public:
        /** One tonal palette: tone (0, 10, 50, 100 ... 1000) → colour. */
        using Tones = QMap<int, QColor>;

        /** The palettes Android exposes; accent3 isn't used by the mapping. */
        struct Palette {
            /** Primary accent (system_accent1_*). */
            Tones Accent1;
            /** Secondary accent (system_accent2_*): focus ring, tonal surfaces. */
            Tones Accent2;
            /** Neutral for backgrounds and text (system_neutral1_*). */
            Tones Neutral1;
            /** Neutral variant for secondary text and edges (system_neutral2_*). */
            Tones Neutral2;
        };

        /** @brief The 13 tone steps Android defines, lightest first. */
        static const QList<int>& ToneSteps();

        /**
         * @brief Whether a palette has every tone the mapping reads.
         * @param In The palettes from the system.
         */
        static bool IsComplete(const Palette& In);

        /**
         * @brief Maps a palette onto a theme document named "System colours".
         * @param In Complete palettes (IsComplete); an incomplete one gives an empty object.
         * @param bDark The dark scheme (Android's night mode) or the light one.
         * @return A theme document for Theme::Load; empty when no accent tone reaches 4.5:1.
         */
        static QJsonObject Build(const Palette& In, bool bDark);

        /**
         * @brief An approximate system palette from one colour (desktop preview and tests only).
         * @param Seed The colour the wallpaper would have given.
         */
        static Palette TonesFromSeed(const QColor& Seed);

        /**
         * @brief WCAG 2 contrast ratio between two opaque colours (1 to 21).
         * @param A First colour.
         * @param B Second colour.
         */
        static double Contrast(const QColor& A, const QColor& B);
    };
} // namespace unsignedhx
