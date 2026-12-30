import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// A settings switch row (14.5.4): label (and an optional description) on the left, the 52 × 32
// track on the right; the whole row toggles. Toggle haptics (MOBILE_UX.md "Haptics").
T.Switch {
    id: control
    property string description: ""

    implicitWidth: 360
    implicitHeight: Math.max(MTokens.rowOneLine, texts.implicitHeight + 2 * MTokens.space.m)
    leftPadding: MTokens.space.l
    rightPadding: MTokens.space.l
    focusPolicy: Qt.StrongFocus
    Accessible.role: Accessible.CheckBox
    Accessible.name: text
    Accessible.description: description
    Accessible.checkable: true
    Accessible.checked: checked
    Accessible.onToggleAction: control.toggle()
    Accessible.onPressAction: control.toggle()
    onToggled: MobilePlatform.haptic(checked ? "toggleOn" : "toggleOff")

    indicator: Rectangle {
        id: track
        x: control.width - width - control.rightPadding
        anchors.verticalCenter: parent.verticalCenter
        width: MTokens.switchWidth
        height: MTokens.switchHeight
        radius: height / 2
        color: control.checked ? Theme.accent : Theme.surfaceRaised
        border.width: control.checked ? 0 : 2
        border.color: Theme.textDisabled
        Behavior on color { ColorAnimation { duration: Theme.motion.fast } }
        Rectangle {
            readonly property real size: control.checked || control.pressed ? 24 : 16
            width: control.pressed ? 28 : size
            height: control.pressed ? 28 : size
            radius: height / 2
            anchors.verticalCenter: parent.verticalCenter
            x: control.checked ? parent.width - width - (parent.height - height) / 2 : (parent.height - height) / 2
            color: control.checked ? Theme.accentText : Theme.textSecondary
            Behavior on x { NumberAnimation { duration: Theme.motion.normal; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.standard } }
            Behavior on width { NumberAnimation { duration: Theme.motion.fast } }
            Icon {
                anchors.centerIn: parent
                visible: control.checked
                name: "check"
                size: 16
                color: Theme.accent
            }
        }
    }
    background: Item {
        MStateLayer { pressed: control.pressed }
        FocusRing { anchors.fill: parent; anchors.margins: 2; shown: control.visualFocus }
    }
    contentItem: Item {
        implicitHeight: texts.implicitHeight
        Column {
            id: texts
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.rightMargin: MTokens.switchWidth + MTokens.space.l
            anchors.verticalCenter: parent.verticalCenter
            MText { width: parent.width; role: "titleSmall"; font.weight: Font.Normal; text: control.text; wrapMode: Text.Wrap }
            MText { width: parent.width; visible: control.description !== ""; role: "body"; secondary: true; text: control.description; wrapMode: Text.Wrap }
        }
    }
}
