import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// Round icon-only button. Needs `toolTip` (also its accessible name: icon buttons have no text).
T.Button {
    id: control
    property string iconName
    property real iconSize: 22
    property string toolTip
    /** Highlighted (e.g. shuffle on, liked). */
    property bool active: false
    /** "plain" (transparent) or "filled" (accent disc: the big play button). */
    property string variant: "plain"

    implicitWidth: 40
    implicitHeight: 40
    focusPolicy: Qt.StrongFocus
    // Enter/Return activate like Space (Qt Quick only maps Space on Windows), plan 9.8.
    Keys.onReturnPressed: (event) => { control.click(); event.accepted = true }
    Keys.onEnterPressed: (event) => { control.click(); event.accepted = true }
    Accessible.name: toolTip
    Accessible.role: Accessible.Button

    contentItem: Item {
        Icon {
            anchors.centerIn: parent
            name: control.iconName
            size: control.iconSize
            color: !control.enabled ? Theme.textDisabled : control.variant === "filled" ? Theme.background
                 : control.active ? Theme.accent : Theme.textPrimary
        }
    }
    background: Rectangle {
        radius: width / 2
        color: control.variant === "filled" ? Theme.textPrimary
             : control.down ? Theme.pressed : control.hovered ? Theme.hover : "transparent"
        scale: control.down && control.variant === "filled" ? 0.94 : 1.0
        Behavior on scale { NumberAnimation { duration: Theme.motion.fast } }
        Behavior on color { ColorAnimation { duration: Theme.motion.fast } }
        FocusRing { shown: control.activeFocus; radius: width / 2 }
    }

    ToolTip {
        text: control.toolTip
        visible: control.hovered && control.toolTip !== ""
    }
}
