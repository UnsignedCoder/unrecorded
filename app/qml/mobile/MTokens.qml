pragma Singleton
import QtQuick
import YtmDesktop

// Phone design tokens (14.5.1, MOBILE_UX.md "Typography, spacing and size specs", ADR-0280).
// Sizes are dp (QML's logical pixels are dp on Android); text sizes are sp: the base size run
// through the user's font scale (MobilePlatform.fontScale, up to 200 %), non-linearly like
// Android 14, so big text grows less than small text. Colours, the font family and every
// duration still come from Theme: the four themes and user themes work unchanged, and
// Theme.motion carries the mobile defaults once the form factor is Mobile.
QtObject {
    id: tokens

    // --- Window size classes (MOBILE_UX.md "Tablets, foldables and landscape") ---
    readonly property int mediumMinWidth: 600
    readonly property int expandedMinWidth: 840
    readonly property int largeMinWidth: 1200
    readonly property int extraLargeMinWidth: 1600
    /** Below this height a phone is in landscape ("compact height"). */
    readonly property int compactMaxHeight: 480
    /** "compact" (< 600 dp), "medium" (600 to 839), "expanded" (840 to 1199), "large" (to 1599), "extraLarge". */
    function sizeClass(width) {
        if (width < mediumMinWidth) return "compact"
        if (width < expandedMinWidth) return "medium"
        if (width < largeMinWidth) return "expanded"
        if (width < extraLargeMinWidth) return "large"
        return "extraLarge"
    }

    // --- Type (sp before scaling; the M3 type scale mapped onto our roles) ---
    /** The user's font scale (Android's Configuration.fontScale; the preview and tests simulate it). */
    readonly property real fontScale: MobilePlatform.fontScale
    readonly property var type: ({
        display:       { size: 36, line: 44, weight: Font.Bold },
        headline:      { size: 28, line: 36, weight: Font.Bold },
        headlineSmall: { size: 24, line: 32, weight: Font.DemiBold },
        title:         { size: 22, line: 28, weight: Font.DemiBold },
        titleSmall:    { size: 16, line: 24, weight: Font.Medium },
        body:          { size: 14, line: 20, weight: Font.Normal },
        caption:       { size: 12, line: 16, weight: Font.Normal },
        label:         { size: 14, line: 20, weight: Font.Medium },
        navLabel:      { size: 12, line: 16, weight: Font.Medium }
    })
    // Android 14's non-linear curve at 200 % (sp → dp). Between 100 % and 200 % the result is
    // blended; past 200 % it grows linearly. Approximation of FontScaleConverterFactory's
    // table: confirm on a device in 14.5.0 (MOBILE_UX.md "Large fonts").
    readonly property var curveFrom: [8, 10, 12, 14, 18, 20, 24, 30, 100]
    readonly property var curveTo: [16, 20, 24, 26, 30, 34, 36, 38, 100]
    /** `size` sp at the current font scale, in dp. */
    function sp(size) {
        const s = fontScale
        if (s <= 1)
            return size * s
        let at200 = size * 2
        for (let i = 0; i + 1 < curveFrom.length; ++i) {
            if (size >= curveFrom[i] && size <= curveFrom[i + 1]) {
                const t = (size - curveFrom[i]) / (curveFrom[i + 1] - curveFrom[i])
                at200 = curveTo[i] + t * (curveTo[i + 1] - curveTo[i])
                break
            }
        }
        if (s >= 2)
            return at200 * s / 2
        return size + (at200 - size) * (s - 1)
    }
    function fontSize(role) { return Math.round(sp((type[role] || type.body).size)) }
    function lineHeight(role) { return Math.round(sp((type[role] || type.body).line)) }
    function weight(role) { return (type[role] || type.body).weight }

    // --- Sizes (dp) ---
    /** Everything tappable is at least this big (Android touch target guidance). */
    readonly property int touchTarget: 48
    readonly property int icon: 24
    readonly property int iconSmall: 20
    readonly property int navBarHeight: 80
    readonly property int navIndicatorWidth: 64
    readonly property int navIndicatorHeight: 32
    readonly property int railWidth: 80
    readonly property int topAppBarHeight: 64
    readonly property int avatar: 32
    readonly property int miniPlayerHeight: 64
    readonly property int miniPlayerInset: 8
    readonly property int miniPlayerRadius: 12
    readonly property int miniArtwork: 48
    readonly property int pillHeight: 32
    /** List rows: one line, a song (48 dp artwork), two lines with 56 dp artwork. */
    readonly property int rowOneLine: 56
    readonly property int rowSong: 64
    readonly property int rowTwoLine: 72
    readonly property int cardArtwork: 152
    readonly property int chipHeight: 32
    readonly property int buttonHeight: 40
    readonly property int sheetRadius: 28
    readonly property int sheetMaxWidth: 640
    readonly property int handleWidth: 32
    readonly property int handleHeight: 4
    readonly property int snackbarMaxWidth: 560
    readonly property int switchWidth: 52
    readonly property int switchHeight: 32
    /** No horizontal swipe starts this close to a side edge (system back owns it). */
    readonly property int edgeExclusion: 24
    readonly property var space: ({ xs: 4, s: 8, m: 12, l: 16, xl: 24, xxl: 32 })
    /** Corner radius scale (M3 shape: extra small to extra large). */
    readonly property var radius: ({ xs: 4, s: 8, m: 12, l: 16, xl: 28 })
    /** Screen margin for a size class: 16 dp on phones, 24 dp from medium up. */
    function margin(sizeClassName) { return sizeClassName === "compact" ? 16 : 24 }
    /** Content never gets wider than this on large windows (centred). */
    readonly property int contentMaxWidth: 1040

    // --- State layers (no hover on touch; pressed is a tint plus the dip) ---
    readonly property real pressedOpacity: 0.10
    readonly property real pressedScale: 0.97

    // --- Easing (bezier control points for Easing.BezierSpline; durations come from Theme.motion) ---
    readonly property var standard: [0.2, 0, 0, 1, 1, 1]
    readonly property var emphasizedDecelerate: [0.05, 0.7, 0.1, 1, 1, 1]
    readonly property var emphasizedAccelerate: [0.3, 0, 0.8, 0.15, 1, 1]
    /** Predictive back's progress curve (Android's in-app back preview). */
    readonly property var predictiveBack: [0.1, 0.1, 0, 1, 1, 1]

    // --- Artwork placeholders ---
    /** Muted tints for artwork that has no picture yet (stable per item: the same id, the same colour). */
    readonly property var placeholderTints: ["#7a4b9e", "#2f6f8f", "#9a5a2f", "#3d7a4f", "#b0485a", "#4a5a9a", "#8a6a2a", "#2f7a74"]
    function tintFor(key) {
        let h = 0
        const text = String(key || "")
        for (let i = 0; i < text.length; ++i)
            h = (h * 31 + text.charCodeAt(i)) | 0
        return placeholderTints[Math.abs(h) % placeholderTints.length]
    }

    // --- Gestures ---
    /** A drag past this fraction of its travel completes (mini player expand, sheet dismiss). */
    readonly property real completeFraction: 0.3
    /** A release faster than this (dp per second) completes regardless of distance. */
    readonly property real flingVelocity: 1000
    /** A drag is recognised after this many dp. */
    readonly property int dragThreshold: 8
}
