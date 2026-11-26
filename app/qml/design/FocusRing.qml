import QtQuick
import YtmDesktop

// Keyboard focus indicator (plan 9.8, ADR-0057). Bind `shown` to the control's activeFocus;
// the ring appears only while the user is navigating with the keyboard (A11y.keyboardNavigation:
// set by Tab/arrows, cleared by a mouse press), so a click never leaves a ring behind.
// Colour from Theme.focus, which a Windows contrast theme replaces with its own.
Rectangle {
    /** The decorated control has active focus. */
    property bool shown: false

    anchors.fill: parent
    anchors.margins: -3
    visible: shown && A11y.keyboardNavigation
    color: "transparent"
    border.width: A11y.highContrast ? 3 : 2
    border.color: Theme.focus
    radius: 8
    Accessible.ignored: true
}
