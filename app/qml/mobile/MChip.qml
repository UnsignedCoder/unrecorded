import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// A filter or suggestion chip (14.5.4): 32 dp pill inside a 48 dp touch area. `checkable`
// chips (filters) show a check when selected and are announced as checkable.
T.AbstractButton {
    id: control
    property string iconName: ""

    implicitWidth: Math.max(MTokens.touchTarget, row.implicitWidth + 2 * MTokens.space.l)
    implicitHeight: Math.max(MTokens.touchTarget, label.implicitHeight + 2 * MTokens.space.s)
    focusPolicy: Qt.StrongFocus
    Accessible.role: checkable ? Accessible.CheckBox : Accessible.Button
    Accessible.name: text
    Accessible.checkable: checkable
    Accessible.checked: checked
    Accessible.onPressAction: control.toggle()
    onToggled: MobilePlatform.haptic(checked ? "toggleOn" : "toggleOff")

    background: Item {
        Rectangle {
            id: pill
            anchors.centerIn: parent
            width: parent.width
            height: Math.max(MTokens.chipHeight, control.implicitHeight - 16)
            radius: MTokens.radius.s
            color: control.checked ? Theme.accent : Theme.surfaceRaised
            border.width: control.checked ? 0 : 1
            border.color: Theme.divider
            Behavior on color { ColorAnimation { duration: Theme.motion.fast } }
            MStateLayer { radius: parent.radius; pressed: control.pressed; tint: control.checked ? Theme.accentText : Theme.textPrimary }
        }
        FocusRing { anchors.fill: pill; shown: control.visualFocus }
    }
    contentItem: Item {
        implicitWidth: row.implicitWidth
        implicitHeight: label.implicitHeight
        Row {
            id: row
            anchors.centerIn: parent
            spacing: MTokens.space.s
            Icon {
                visible: control.checked || control.iconName !== ""
                name: control.checked ? "check" : control.iconName
                size: 18
                color: control.checked ? Theme.accentText : Theme.textPrimary
                anchors.verticalCenter: parent.verticalCenter
            }
            MText {
                id: label
                role: "label"
                text: control.text
                elide: Text.ElideNone
                color: control.checked ? Theme.accentText : Theme.textPrimary
                anchors.verticalCenter: parent.verticalCenter
            }
        }
    }
}
