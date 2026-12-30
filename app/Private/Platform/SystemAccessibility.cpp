#include "app/Public/Platform/SystemAccessibility.h"

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace unsignedhx {

QMap<QString, QColor> HighContrastPalette() {
#ifdef Q_OS_WIN
    const auto Sys = [](int Index, int Alpha = 255) {
        const COLORREF C = GetSysColor(Index);
        return QColor(GetRValue(C), GetGValue(C), GetBValue(C), Alpha);
    };
    // A contrast theme has few colours on purpose: window, text, highlight, disabled,
    // hyperlink, button face. Every theme token maps onto them (ADR-0057: high contrast
    // replaces our palette entirely); no greys or tints of our own survive.
    return {
        {QStringLiteral("background"), Sys(COLOR_WINDOW)},          {QStringLiteral("surface"), Sys(COLOR_WINDOW)},
        {QStringLiteral("surfaceRaised"), Sys(COLOR_BTNFACE)},      {QStringLiteral("overlay"), Sys(COLOR_WINDOW, 230)},
        {QStringLiteral("textPrimary"), Sys(COLOR_WINDOWTEXT)},     {QStringLiteral("textSecondary"), Sys(COLOR_WINDOWTEXT)},
        {QStringLiteral("textDisabled"), Sys(COLOR_GRAYTEXT)},      {QStringLiteral("accent"), Sys(COLOR_HIGHLIGHT)},
        {QStringLiteral("accentText"), Sys(COLOR_HIGHLIGHTTEXT)},   {QStringLiteral("divider"), Sys(COLOR_WINDOWTEXT)},
        {QStringLiteral("hover"), Sys(COLOR_HIGHLIGHT, 64)},        {QStringLiteral("pressed"), Sys(COLOR_HIGHLIGHT, 128)},
        {QStringLiteral("focus"), Sys(COLOR_HOTLIGHT)},             {QStringLiteral("danger"), Sys(COLOR_HOTLIGHT)},
        {QStringLiteral("success"), Sys(COLOR_HOTLIGHT)},
        // Layered surfaces become opaque system surfaces: translucency costs contrast (ADR-0151).
        {QStringLiteral("acrylic"), Sys(COLOR_WINDOW)},             {QStringLiteral("acrylicRaised"), Sys(COLOR_BTNFACE)},
        {QStringLiteral("hairline"), Sys(COLOR_WINDOWTEXT)},        {QStringLiteral("shadow"), Sys(COLOR_WINDOW, 0)},
        {QStringLiteral("tooltip"), Sys(COLOR_BTNFACE)},
        // Snackbar actions on the inverse surface (window text as the fill): the window colour, like the label.
        {QStringLiteral("inverseAccent"), Sys(COLOR_WINDOW)},
        // The tint over blurred artwork behind Now Playing's text: opaque, so the text sits on
        // the system window colour and not on the cover (it was missing, so the theme's
        // translucent tint stayed under system-coloured text).
        {QStringLiteral("visualizerAcrylic"), Sys(COLOR_WINDOW)},
    };
#else
    return {};
#endif
}

SystemAccessibilitySettings QuerySystemAccessibility() {
    SystemAccessibilitySettings Out;
#ifdef Q_OS_WIN
    BOOL bAnimations = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &bAnimations, 0)) {
        Out.bReducedMotion = !bAnimations;
    }
    HIGHCONTRASTW Contrast{sizeof(HIGHCONTRASTW)};
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(Contrast), &Contrast, 0)) {
        Out.bHighContrast = (Contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
        // lpszDefaultScheme points at user32's own buffer: the same pointer on every call, and
        // user32 writes the scheme name into it each time. Never free it. A LocalFree here
        // freed that buffer under user32, whose next SPI_GETHIGHCONTRAST wrote into freed heap
        // memory; the QML tests then crashed at random (0xC0000409 at exit, access violations
        // in Qt teardown).
    }
    if (Out.bHighContrast) {
        Out.HighContrastColours = HighContrastPalette();
    }
#endif
    return Out;
}

} // namespace unsignedhx
