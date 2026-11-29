import QtQuick
import QtQuick.Effects
import YtmDesktop

// A layered surface (ADR-0151): the translucent raised material (Theme.acrylicRaised) with a
// 1 px hairline edge instead of a heavy border, and, when `elevated`, a soft drop shadow
// (Theme.shadow, offset Theme.material.elevation). Used by menus, dialogs, tooltips and toasts.
// The shadow is a layer, so it is only for floating surfaces that show one at a time, never
// for rows. A Windows contrast theme makes the surface opaque and the shadow transparent.
Rectangle {
    id: root
    /** Draws the drop shadow (floating surfaces: menus, dialogs, toasts). */
    property bool elevated: false
    /** The edge colour (a dialog asking for something destructive tints it). */
    property color edgeColor: Theme.hairline
    /** The material's tint (translucent in every built-in theme). */
    property color tint: Theme.acrylicRaised
    /**
     * Opaque (ADR-0232): the tint is laid over an opaque base (the theme's background), so
     * nothing behind shows through. For panels and menus that hold text and controls: with
     * no backdrop blur, 8 % of the page through them read as see-through (1.0.1).
     */
    property bool solid: false
    /** The base under a solid surface (the theme background, made opaque). */
    property color base: Theme.background

    /** `c` with full alpha. */
    function opaque(c) { return Qt.rgba(c.r, c.g, c.b, 1) }

    color: solid ? opaque(Qt.tint(opaque(base), tint)) : tint
    radius: Theme.radius.m
    border.width: 1
    border.color: edgeColor

    layer.enabled: elevated && Theme.material.elevation > 0 && Theme.shadow.a > 0
    layer.effect: MultiEffect {
        shadowEnabled: true
        shadowColor: Theme.shadow
        shadowBlur: 1.0
        shadowVerticalOffset: Theme.material.elevation / 2
        autoPaddingEnabled: true
    }
}
