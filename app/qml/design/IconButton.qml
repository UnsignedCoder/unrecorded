import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// Round icon-only button. Needs `toolTip` (also its accessible name: icon buttons have no text).
// Motion (ADR-0150): it dips when pressed, the glyph cross-fades when `iconName` changes (play
// and pause morph into each other, a thumb fills), and it pops once when it turns `active`
// (liked, shuffle on). All of it reads Theme.motion, so it stops when animation is off.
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

    readonly property color glyphColor: !control.enabled ? Theme.textDisabled : control.variant === "filled" ? Theme.background
                                       : control.active ? Theme.accent : Theme.textPrimary

    // The glyph swap: the old one shrinks and fades while the new one grows in. The outgoing
    // Icon only has a source during the swap, so idle buttons hold one image, not two.
    onIconNameChanged: {
        if (Theme.motion.fast <= 0 || shown.name === "" || shown.name === iconName) {
            shown.name = iconName
            return
        }
        leaving.name = shown.name
        shown.name = iconName
        swap.restart()
    }
    Component.onCompleted: shown.name = iconName
    // Turning active (like, shuffle on) gives one small pop.
    onActiveChanged: if (active && Theme.motion.fast > 0) pop.restart()

    contentItem: Item {
        Icon {
            id: shown
            anchors.centerIn: parent
            size: control.iconSize
            color: control.glyphColor
            Behavior on color { ColorAnimation { duration: Theme.motion.fast } }
        }
        Icon {
            id: leaving
            anchors.centerIn: parent
            size: control.iconSize
            color: control.glyphColor
            visible: swap.running
            onVisibleChanged: if (!visible) name = ""
        }
        ParallelAnimation {
            id: swap
            NumberAnimation { target: shown; property: "opacity"; from: 0; to: 1; duration: Theme.motion.normal; easing.type: Easing.OutCubic }
            NumberAnimation { target: shown; property: "scale"; from: 0.6; to: 1; duration: Theme.motion.normal; easing.type: Easing.OutBack }
            NumberAnimation { target: leaving; property: "opacity"; from: 1; to: 0; duration: Theme.motion.fast }
            NumberAnimation { target: leaving; property: "scale"; from: 1; to: 0.6; duration: Theme.motion.fast }
        }
    }
    background: Rectangle {
        radius: width / 2
        color: control.variant === "filled" ? Theme.textPrimary
             : control.down ? Theme.pressed : control.hovered ? Theme.hover : "transparent"
        scale: control.down ? (control.variant === "filled" ? 0.92 : 0.9) : 1.0
        Behavior on scale { NumberAnimation { duration: Theme.motion.fast; easing.type: Easing.OutCubic } }
        Behavior on color { ColorAnimation { duration: Theme.motion.fast } }
        FocusRing { shown: control.activeFocus; radius: width / 2 }
    }
    SequentialAnimation {
        id: pop
        NumberAnimation { target: control.contentItem; property: "scale"; to: 1.25; duration: Theme.motion.fast; easing.type: Easing.OutCubic }
        NumberAnimation { target: control.contentItem; property: "scale"; to: 1; duration: Theme.motion.normal; easing.type: Easing.OutBack }
    }

    ToolTip {
        text: control.toolTip
        visible: control.hovered && control.toolTip !== ""
    }
}
