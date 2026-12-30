import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// A text button (14.5.4): "filled" (the one main action), "tonal", "outlined" or "text". The
// visible shape is 40 dp high; the touch area is at least 48 dp and grows with the font scale.
T.AbstractButton {
    id: control
    property string variant: "filled"
    property string iconName: ""
    property color contentColor: variant === "filled" ? Theme.accentText : variant === "text" ? Theme.accent : Theme.textPrimary

    implicitWidth: Math.max(MTokens.touchTarget, row.implicitWidth + 2 * (iconName !== "" ? MTokens.space.l : MTokens.space.xl))
    implicitHeight: Math.max(MTokens.touchTarget, label.implicitHeight + 2 * MTokens.space.m)
    focusPolicy: Qt.StrongFocus
    Accessible.role: Accessible.Button
    Accessible.name: text
    Accessible.onPressAction: control.clicked()

    background: Item {
        Rectangle {
            id: shape
            anchors.centerIn: parent
            width: parent.width
            height: Math.max(MTokens.buttonHeight, control.implicitHeight - 8)
            radius: height / 2
            color: control.variant === "filled" ? Theme.accent : control.variant === "tonal" ? Theme.surfaceRaised : "transparent"
            border.width: control.variant === "outlined" ? 1 : 0
            border.color: Theme.divider
            opacity: control.enabled ? 1 : 0.38
            scale: control.pressed ? MTokens.pressedScale : 1
            Behavior on scale { NumberAnimation { duration: Theme.motion.fast; easing.type: Easing.OutCubic } }
            MStateLayer { radius: parent.radius; pressed: control.pressed; tint: control.contentColor }
        }
        FocusRing { anchors.fill: shape; shown: control.visualFocus; radius: shape.radius + 3 }
    }
    contentItem: Item {
        implicitWidth: row.implicitWidth
        implicitHeight: label.implicitHeight
        Row {
            id: row
            anchors.centerIn: parent
            spacing: MTokens.space.s
            Icon {
                visible: control.iconName !== ""
                name: control.iconName
                size: MTokens.iconSmall
                color: control.contentColor
                anchors.verticalCenter: parent.verticalCenter
            }
            MText {
                id: label
                role: "label"
                text: control.text
                color: control.enabled ? control.contentColor : Theme.textDisabled
                elide: Text.ElideNone
                anchors.verticalCenter: parent.verticalCenter
            }
        }
    }
}
