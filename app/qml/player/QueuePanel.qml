import QtQuick
import YtmDesktop

// The queue drawer on the right (7.3): "Playing from <context>" (a link back to the playlist,
// album or artist), clear upcoming, save as playlist, and the reorderable QueueList.
Rectangle {
    id: panel
    color: Theme.surfaceRaised
    implicitWidth: 380

    /** The "save queue as playlist" dialog (or its sign-in explanation); open() it. */
    property alias saveDialog: saveDialog

    Rectangle { width: 1; height: parent.height; color: Theme.divider }

    Column {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: Theme.spacing.l
        spacing: Theme.spacing.xs

        Item {
            width: parent.width
            height: 40
            Label { anchors.verticalCenter: parent.verticalCenter; role: "headline"; text: qsTr("Queue") }
            Row {
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                IconButton {
                    iconName: "playlist-add"
                    enabled: list.count > 0
                    toolTip: EngineBridge.signedIn ? qsTr("Save queue as playlist") : qsTr("Save queue as playlist (needs sign-in)")
                    onClicked: saveDialog.open()
                }
                IconButton {
                    iconName: "close"
                    toolTip: qsTr("Close queue")
                    onClicked: PlayerUi.queueOpen = false
                }
            }
        }
        Item {
            width: parent.width
            height: 24
            visible: contextText.text !== ""
            Label {
                id: contextText
                width: parent.width - clearButton.width - Theme.spacing.s
                anchors.verticalCenter: parent.verticalCenter
                role: "caption"
                secondary: true
                text: PlayerUi.contextLabel(PlayerBridge.queueContext)
                font.underline: contextHover.hovered && !!PlayerBridge.queueContext.id
                HoverHandler { id: contextHover; enabled: !!PlayerBridge.queueContext.id; cursorShape: Qt.PointingHandCursor }
                TapHandler { enabled: !!PlayerBridge.queueContext.id; onTapped: PlayerUi.openContext(PlayerBridge.queueContext) }
                // A link to the playlist/album the queue came from: Tab stop, Enter opens (9.8).
                activeFocusOnTab: !!PlayerBridge.queueContext.id
                Accessible.role: PlayerBridge.queueContext.id ? Accessible.Link : Accessible.StaticText
                Accessible.name: text
                Accessible.onPressAction: if (PlayerBridge.queueContext.id) PlayerUi.openContext(PlayerBridge.queueContext)
                Keys.onReturnPressed: PlayerUi.openContext(PlayerBridge.queueContext)
                Keys.onEnterPressed: PlayerUi.openContext(PlayerBridge.queueContext)
                FocusRing { shown: parent.activeFocus; radius: Theme.radius.s }
            }
            Button {
                id: clearButton
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                variant: "text"
                text: qsTr("Clear")
                enabled: list.count > 1
                onClicked: list.queueModel.clearUpcoming()
            }
        }
    }

    QueueList {
        id: list
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: header.bottom
        anchors.bottom: parent.bottom
        anchors.margins: Theme.spacing.s
        anchors.topMargin: Theme.spacing.m
    }
    Label {
        anchors.centerIn: list
        visible: list.count === 0
        secondary: true
        text: qsTr("Nothing queued. Play a song, album or radio to fill it.")
    }

    SaveQueueDialog { id: saveDialog }
}
