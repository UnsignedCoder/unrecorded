import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// A small "i" next to a setting that isn't self-explanatory. Hovering shows `explanation` after the
// tooltip delay; clicking shows it at once and keeps it up while the pointer stays (a second
// click hides it). Keyboard: focus it and press Space or Enter. Screen readers get the text as
// the button's description (UI polish 2026-11-27).
T.AbstractButton {
    id: control
    /** The explanation (plain text, wraps). Not `text`: that is a final property of AbstractButton. */
    property string explanation
    /** What it explains, for screen readers ("About Crossfade"). */
    property string topic: ""
    /** Clicked open: shown without the delay until the pointer leaves or focus moves on. */
    property bool pinned: false

    implicitWidth: 24
    implicitHeight: 24
    focusPolicy: Qt.StrongFocus
    hoverEnabled: true
    Accessible.role: Accessible.Button
    Accessible.name: topic !== "" ? qsTr("About %1").arg(topic) : qsTr("More information")
    Accessible.description: explanation
    Keys.onReturnPressed: (event) => { control.click(); event.accepted = true }
    Keys.onEnterPressed: (event) => { control.click(); event.accepted = true }
    Keys.onEscapePressed: (event) => { control.pinned = false; event.accepted = true }

    /** Opened from the keyboard (Space/Enter without the pointer on it): stays until focus leaves. */
    property bool pinnedFromKeyboard: false

    onClicked: {
        pinned = !pinned
        pinnedFromKeyboard = pinned && !hovered
    }
    // A mouse-opened explanation closes when the pointer leaves, even though the click gave
    // the button focus; a keyboard-opened one closes when focus moves on.
    onHoveredChanged: if (!hovered && !pinnedFromKeyboard) pinned = false
    onActiveFocusChanged: if (!activeFocus) { pinned = false; pinnedFromKeyboard = false }

    contentItem: Item {
        Icon {
            anchors.centerIn: parent
            name: "info"
            size: 16
            color: control.hovered || control.pinned ? Theme.textPrimary : Theme.textSecondary
            Behavior on color { ColorAnimation { duration: Theme.motion.fast } }
        }
    }
    background: Rectangle {
        radius: width / 2
        color: control.down ? Theme.pressed : control.hovered || control.pinned ? Theme.hover : "transparent"
        Behavior on color { ColorAnimation { duration: Theme.motion.fast } }
        FocusRing { shown: control.activeFocus; radius: width / 2 }
    }

    ToolTip {
        text: control.explanation
        maxWidth: 340
        delay: control.pinned ? 0 : Theme.tooltipDelay
        timeout: -1
        visible: control.explanation !== "" && (control.pinned || control.hovered)
    }
}
