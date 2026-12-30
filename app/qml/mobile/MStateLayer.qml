import QtQuick
import YtmDesktop

// The pressed state of a touch control (MOBILE_UX.md: no hover on mobile; a 10 % tint while
// pressed). Fills its parent; `radius` follows the control's shape.
Rectangle {
    /** The control is held down. */
    property bool pressed: false
    /** The tint (the content colour of the control it sits on). */
    property color tint: Theme.textPrimary

    anchors.fill: parent
    color: tint
    opacity: pressed ? MTokens.pressedOpacity : 0
    Accessible.ignored: true
    Behavior on opacity { NumberAnimation { duration: Theme.motion.fast } }
}
