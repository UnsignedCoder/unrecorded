import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// One entry of ContextMenu: optional icon + text.
T.MenuItem {
    id: control
    property string iconName: ""
    implicitWidth: 240
    implicitHeight: 36
    // Hidden entries collapse, so menus can show items conditionally (TrackMenu, CardMenu).
    height: visible ? implicitHeight : 0
    leftPadding: Theme.spacing.m
    rightPadding: Theme.spacing.m
    font.family: Theme.fontFamily
    font.pixelSize: Theme.font.body
    Accessible.name: text

    contentItem: Row {
        spacing: Theme.spacing.m
        Icon {
            name: control.iconName
            visible: control.iconName !== ""
            size: 18
            color: control.enabled ? Theme.textPrimary : Theme.textDisabled
            anchors.verticalCenter: parent.verticalCenter
        }
        Text {
            textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
            text: control.text
            font: control.font
            color: control.enabled ? Theme.textPrimary : Theme.textDisabled
            anchors.verticalCenter: parent.verticalCenter
        }
    }
    background: Rectangle {
        radius: Theme.radius.s
        color: control.highlighted ? Theme.hover : "transparent"
    }
}
