import QtQuick
import YtmDesktop

// A designed empty / signed-out state: a large icon in a soft disc, a headline, a line of
// explanation and an optional action (Library signed out, no search matches, empty history).
Column {
    id: control
    property string iconName: "library"
    property string title
    property string body
    property string actionText: ""
    property string actionIcon: ""
    signal actionClicked()

    width: 420
    spacing: Theme.spacing.m

    Rectangle {
        anchors.horizontalCenter: parent.horizontalCenter
        width: 96
        height: 96
        radius: width / 2
        color: Theme.surfaceRaised
        Icon {
            anchors.centerIn: parent
            name: control.iconName
            size: 44
            color: Theme.textSecondary
        }
    }
    Item { width: 1; height: Theme.spacing.s }
    Label {
        width: parent.width
        horizontalAlignment: Text.AlignHCenter
        role: "headline"
        wrapMode: Text.Wrap
        text: control.title
    }
    Label {
        width: parent.width
        visible: text !== ""
        horizontalAlignment: Text.AlignHCenter
        secondary: true
        wrapMode: Text.Wrap
        text: control.body
    }
    Item { width: 1; height: Theme.spacing.s; visible: action.visible }
    Button {
        id: action
        anchors.horizontalCenter: parent.horizontalCenter
        visible: control.actionText !== ""
        text: control.actionText
        iconName: control.actionIcon
        onClicked: control.actionClicked()
    }
}
