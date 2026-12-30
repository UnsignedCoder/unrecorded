import QtQuick
import YtmDesktop

// An empty, signed-out or error state on a phone page (14.6.3): a glyph, a title, a line of
// explanation and at most one action, centred in the space it's given. Text wraps at any font
// scale; the action is a 48 dp button. The whole block is one readable node for TalkBack, and
// the button stays its own.
Column {
    id: root
    property string iconName: "library"
    property string title: ""
    property string body: ""
    property string actionText: ""
    property string actionIcon: ""
    /** Errors use the danger colour for the glyph. */
    property bool error: false
    signal actionClicked()

    spacing: MTokens.space.m
    topPadding: MTokens.space.xl
    bottomPadding: MTokens.space.xl

    Item {
        width: parent.width
        height: 64
        Accessible.role: Accessible.StaticText
        Accessible.name: root.title + (root.body !== "" ? ". " + root.body : "")
        Rectangle {
            anchors.centerIn: parent
            width: 64
            height: 64
            radius: 32
            color: Theme.surfaceRaised
            Icon {
                anchors.centerIn: parent
                name: root.iconName
                size: 28
                color: root.error ? Theme.danger : Theme.textSecondary
            }
        }
    }
    MText {
        width: parent.width
        role: "title"
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        maximumLineCount: 3
        text: root.title
    }
    MText {
        width: parent.width
        visible: text !== ""
        secondary: true
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        maximumLineCount: 6
        text: root.body
    }
    MButton {
        objectName: "emptyStateAction"
        visible: root.actionText !== ""
        anchors.horizontalCenter: parent.horizontalCenter
        width: Math.min(implicitWidth, root.width)
        variant: root.error ? "tonal" : "filled"
        iconName: root.actionIcon
        text: root.actionText
        onClicked: root.actionClicked()
    }
}
