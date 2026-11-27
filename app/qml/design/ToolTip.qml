import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// Delayed tooltip above its parent (below it when there's no room), on the overlay so it sits
// over every other element. A dark acrylic surface with the hairline edge and a soft shadow
// (Theme.tooltip), so it reads over artwork and white controls alike. The hover delay is the
// user's (Settings > Developer, `ui.tooltip_delay_ms`); long text wraps at `maxWidth`.
T.ToolTip {
    id: control
    /** Widest the bubble gets before the text wraps. */
    property real maxWidth: 320

    delay: Theme.tooltipDelay
    timeout: 6000
    // A template sizes nothing by itself: without these the popup is 0 x 0 and its text
    // spills out with no background (the bug fixed 2026-11-27).
    implicitWidth: Math.min(maxWidth, Math.max(implicitBackgroundWidth + leftInset + rightInset, implicitContentWidth + leftPadding + rightPadding))
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset, implicitContentHeight + topPadding + bottomPadding)
    x: parent ? Math.round((parent.width - width) / 2) : 0
    y: -height - Theme.spacing.xs
    // Keeps the bubble inside the window; near the top edge Popup flips it under the parent.
    margins: Theme.spacing.xs
    topPadding: Theme.spacing.xs + 1
    bottomPadding: Theme.spacing.xs + 1
    leftPadding: Theme.spacing.s + 2
    rightPadding: Theme.spacing.s + 2
    font.family: Theme.fontFamily
    font.pixelSize: Theme.font.caption
    closePolicy: T.Popup.CloseOnEscape | T.Popup.CloseOnPressOutsideParent | T.Popup.CloseOnReleaseOutsideParent

    contentItem: Text {
        textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
        text: control.text
        font: control.font
        color: Theme.textPrimary
        wrapMode: Text.Wrap
        // Lets implicitWidth shrink to short text but wrap long text at maxWidth.
        width: Math.min(implicitWidth, control.maxWidth - control.leftPadding - control.rightPadding)
    }
    background: Surface {
        color: Theme.tooltip
        radius: Theme.radius.s
        elevated: true
    }
    enter: Transition {
        ParallelAnimation {
            NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.fast; easing.type: Easing.OutCubic }
            NumberAnimation { property: "scale"; from: 0.96; to: 1; duration: Theme.motion.fast; easing.type: Easing.OutCubic }
        }
    }
    exit: Transition { NumberAnimation { property: "opacity"; from: 1; to: 0; duration: Theme.motion.fast } }
}
