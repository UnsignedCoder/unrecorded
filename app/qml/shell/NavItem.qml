import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// One sidebar entry: optional icon, label, optional second line; highlighted when selected.
T.ItemDelegate {
    id: control
    property string iconName: ""
    property string secondaryText: ""
    property bool selected: false

    implicitHeight: secondaryText !== "" ? 52 : 44
    leftPadding: Theme.spacing.m
    rightPadding: Theme.spacing.m
    focusPolicy: Qt.StrongFocus
    Accessible.name: text
    Accessible.role: Accessible.PageTab
    Accessible.selected: selected

    contentItem: Row {
        spacing: Theme.spacing.l
        Icon {
            visible: control.iconName !== ""
            name: control.iconName
            size: 22
            color: control.selected ? Theme.textPrimary : Theme.textSecondary
            anchors.verticalCenter: parent.verticalCenter
        }
        Column {
            anchors.verticalCenter: parent.verticalCenter
            width: control.availableWidth - (control.iconName !== "" ? 22 + Theme.spacing.l : 0)
            Label {
                width: parent.width
                text: control.text
                role: control.iconName !== "" ? "title" : "body"
                color: control.selected ? Theme.textPrimary : Theme.textSecondary
            }
            Label {
                width: parent.width
                visible: control.secondaryText !== ""
                text: control.secondaryText
                role: "caption"
                secondary: true
            }
        }
    }
    background: Rectangle {
        radius: Theme.radius.m
        color: control.selected ? Theme.pressed : control.hovered ? Theme.hover : "transparent"
        FocusRing { visible: control.visualFocus; radius: Theme.radius.m + 2 }
    }
}
