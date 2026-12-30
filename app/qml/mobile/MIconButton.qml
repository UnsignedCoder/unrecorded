import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// A 48 dp icon button (14.5.4). `text` is its accessible name (not drawn). `variant`:
// "standard" (icon only), "filled" (accent circle, the main action) or "tonal" (raised circle).
// `visualSize` is the circle's size; the touch area never shrinks below 48 dp.
T.AbstractButton {
    id: control
    property string iconName: ""
    property string variant: "standard"
    property color iconColor: variant === "filled" ? Theme.accentText : Theme.textPrimary
    property real iconSize: MTokens.icon
    property real visualSize: 40
    /** A toggle that is on (shuffle, like): the icon takes the accent colour. */
    property bool selected: false

    implicitWidth: Math.max(MTokens.touchTarget, visualSize)
    implicitHeight: Math.max(MTokens.touchTarget, visualSize)
    focusPolicy: Qt.StrongFocus
    Accessible.role: checkable ? Accessible.CheckBox : Accessible.Button
    Accessible.name: text
    Accessible.checkable: checkable
    Accessible.checked: checked
    Accessible.onPressAction: control.clicked()

    background: Item {
        Rectangle {
            id: disc
            anchors.centerIn: parent
            width: control.visualSize
            height: control.visualSize
            radius: width / 2
            color: control.variant === "filled" ? Theme.accent : control.variant === "tonal" ? Theme.surfaceRaised : "transparent"
            scale: control.pressed ? MTokens.pressedScale : 1
            Behavior on scale { NumberAnimation { duration: Theme.motion.fast; easing.type: Easing.OutCubic } }
            MStateLayer {
                radius: parent.radius
                pressed: control.pressed
                tint: control.variant === "filled" ? Theme.accentText : Theme.textPrimary
            }
        }
        FocusRing { anchors.fill: disc; shown: control.visualFocus; radius: disc.radius + 3 }
    }
    contentItem: Item {
        Icon {
            anchors.centerIn: parent
            name: control.iconName
            size: control.iconSize
            color: !control.enabled ? Theme.textDisabled : control.selected ? Theme.accent : control.iconColor
            scale: control.pressed ? MTokens.pressedScale : 1
        }
    }
}
