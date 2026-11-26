import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// Rounded search box with a leading search icon and a clear button. Emits `submitted(text)` on Enter.
T.TextField {
    id: control
    signal submitted(string text)

    implicitWidth: 480
    implicitHeight: 40
    leftPadding: 44
    rightPadding: clear.visible ? 40 : Theme.spacing.l
    verticalAlignment: TextInput.AlignVCenter
    color: Theme.textPrimary
    selectionColor: Theme.accent
    selectedTextColor: Theme.accentText
    placeholderTextColor: Theme.textSecondary
    font.family: Theme.fontFamily
    font.pixelSize: Theme.font.body
    maximumLength: 200
    selectByMouse: true
    Accessible.name: placeholderText
    Accessible.role: Accessible.EditableText
    onAccepted: if (text.trim() !== "") submitted(text.trim())
    Keys.onEscapePressed: { text = ""; focus = false }

    background: Rectangle {
        radius: Theme.radius.m
        color: control.activeFocus ? Theme.surfaceRaised : Theme.surface
        border.width: control.activeFocus ? 1 : 0
        border.color: Theme.divider
        Icon {
            x: Theme.spacing.m
            anchors.verticalCenter: parent.verticalCenter
            name: "search"
            size: 20
            color: Theme.textSecondary
        }
    }
    // Templates' TextField leaves the placeholder to the style.
    Text {
        textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
        x: control.leftPadding
        width: control.width - control.leftPadding - control.rightPadding
        height: control.height
        verticalAlignment: Text.AlignVCenter
        visible: control.text === "" && !control.preeditText
        text: control.placeholderText
        color: control.placeholderTextColor
        font: control.font
        elide: Text.ElideRight
    }
    IconButton {
        id: clear
        anchors.right: parent.right
        anchors.rightMargin: 4
        anchors.verticalCenter: parent.verticalCenter
        width: 32
        height: 32
        iconSize: 18
        iconName: "close"
        toolTip: qsTr("Clear search")
        visible: control.text !== ""
        onClicked: { control.text = ""; control.forceActiveFocus() }
    }
}
