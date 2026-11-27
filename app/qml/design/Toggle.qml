import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// On/off switch with a text label on the left (settings rows). Space toggles it from the keyboard.
T.Switch {
    id: control
    implicitWidth: implicitContentWidth + leftPadding + rightPadding + 52
    implicitHeight: 40
    font.family: Theme.fontFamily
    font.pixelSize: Theme.font.body
    focusPolicy: Qt.StrongFocus
    // Enter/Return activate like Space (Qt Quick only maps Space on Windows), plan 9.8.
    Keys.onReturnPressed: (event) => { control.click(); event.accepted = true }
    Keys.onEnterPressed: (event) => { control.click(); event.accepted = true }
    /** Accessible name when the visible label sits outside the control (a settings row's title), 9.8. */
    property string accessibleName: ""
    Accessible.name: accessibleName !== "" ? accessibleName : text
    Accessible.checkable: true
    Accessible.checked: checked

    /** Optional explanation: an "i" after the label shows it (InfoButton). */
    property string info: ""

    contentItem: Item {
        implicitWidth: label.implicitWidth + (infoButton.visible ? infoButton.width + Theme.spacing.xs : 0)
        implicitHeight: label.implicitHeight
        Text {
            id: label
            textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
            anchors.verticalCenter: parent.verticalCenter
            // Room for the switch (60) and the info button.
            width: Math.min(implicitWidth, parent.width - 60 - (infoButton.visible ? infoButton.width + Theme.spacing.xs : 0))
            text: control.text
            font: control.font
            color: control.enabled ? Theme.textPrimary : Theme.textDisabled
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }
        InfoButton {
            id: infoButton
            visible: control.info !== ""
            anchors.left: label.right
            anchors.leftMargin: Theme.spacing.xs
            anchors.verticalCenter: parent.verticalCenter
            explanation: control.info
            topic: control.text
        }
    }
    indicator: Rectangle {
        x: control.width - width - control.rightPadding
        anchors.verticalCenter: parent.verticalCenter
        width: 44
        height: 24
        radius: height / 2
        color: control.checked ? Theme.accent : Theme.surfaceRaised
        border.color: control.checked ? Theme.accent : Theme.divider
        Behavior on color { ColorAnimation { duration: Theme.motion.fast } }
        Rectangle {
            width: 18
            height: 18
            radius: 9
            anchors.verticalCenter: parent.verticalCenter
            x: control.checked ? parent.width - width - 3 : 3
            color: control.checked ? Theme.accentText : Theme.textSecondary
            Behavior on x { NumberAnimation { duration: Theme.motion.fast } }
        }
        FocusRing { shown: control.activeFocus; radius: parent.radius + 2 }
    }
}
