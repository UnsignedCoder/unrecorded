import QtQuick
import YtmDesktop

// The Jam chat drawer (10.7.3). Messages are PLAIN TEXT from other participants: Label renders
// with Text.PlainText, links are not clickable, and nothing is ever interpreted as markup.
// Sending respects the room's rate limit (the engine refuses early and the toast says so).
Rectangle {
    id: drawer
    property bool open: false
    width: 340
    color: Theme.surface
    border.color: Theme.divider
    x: open ? parent.width - width : parent.width
    visible: x < parent.width
    Behavior on x { NumberAnimation { duration: Theme.motion.normal; easing.type: Easing.OutCubic } }
    Accessible.role: Accessible.Pane
    Accessible.name: qsTr("Jam chat")

    Item {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: 48
        Label { anchors.left: parent.left; anchors.leftMargin: Theme.spacing.l; anchors.verticalCenter: parent.verticalCenter; role: "title"; text: qsTr("Chat") }
        IconButton {
            anchors.right: parent.right
            anchors.rightMargin: Theme.spacing.s
            anchors.verticalCenter: parent.verticalCenter
            iconName: "close"
            toolTip: qsTr("Close chat")
            Accessible.name: qsTr("Close chat")
            onClicked: drawer.open = false
        }
    }

    ListView {
        id: messages
        anchors.top: header.bottom
        anchors.bottom: composer.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.margins: Theme.spacing.m
        clip: true
        spacing: Theme.spacing.s
        model: Jam.chat
        onCountChanged: positionViewAtEnd()
        delegate: Column {
            required property var modelData
            width: messages.width
            spacing: 2
            Label {
                width: parent.width
                role: "caption"
                secondary: true
                text: modelData.isSelf ? qsTr("You") : modelData.name
            }
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                text: modelData.text
            }
        }
        EmptyState {
            anchors.centerIn: parent
            visible: messages.count === 0
            width: parent.width
            title: qsTr("No messages yet")
        }
    }

    Row {
        id: composer
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: Theme.spacing.m
        spacing: Theme.spacing.s
        TextField {
            id: input
            width: parent.width - send.width - parent.spacing
            placeholderText: qsTr("Say something")
            maximumLength: Jam.chatMaxChars
            Accessible.name: qsTr("Chat message")
            onAccepted: send.clicked()
        }
        Button {
            id: send
            text: qsTr("Send")
            enabled: input.text.trim() !== "" && Jam.connection === "connected"
            onClicked: {
                Jam.sendChat(input.text)
                input.text = ""
            }
        }
    }
}
