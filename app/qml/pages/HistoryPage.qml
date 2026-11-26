import QtQml
import QtQuick
import YtmDesktop

// History (7.10): what you listened to, newest first, grouped by day. Read from the local
// listening history (HistoryRecorder, listening.db), so it works signed out and offline.
// Per-entry remove and clear-all use the engine's residue-free deletes; rows play or queue.
Item {
    id: page
    required property var router
    signal toast(string text)

    HistoryModel {
        id: history
        onDeleted: (ok, message) => page.toast(message)
    }
    QueueListModel { id: queue }

    Column {
        id: top
        x: Theme.spacing.xl
        y: Theme.spacing.l
        width: parent.width - Theme.spacing.xl * 2
        spacing: Theme.spacing.s
        Item {
            width: parent.width
            height: Math.max(heading.implicitHeight, 40)
            Label { id: heading; anchors.verticalCenter: parent.verticalCenter; role: "display"; text: qsTr("History") }
            Button {
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                visible: history.count > 0
                variant: "tonal"
                iconName: "close"
                text: qsTr("Clear all history")
                onClicked: confirmClear.open()
            }
        }
        Label {
            secondary: true
            role: "caption"
            text: qsTr("Kept only on this computer. Removing a play deletes it for good, backups included.")
        }
    }

    ListView {
        id: list
        anchors.top: top.bottom
        anchors.topMargin: Theme.spacing.l
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        leftMargin: Theme.spacing.xl
        rightMargin: Theme.spacing.xl
        bottomMargin: Theme.spacing.xxl
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        model: history
        section.property: "dayLabel"
        section.criteria: ViewSection.FullString
        section.delegate: Label {
            required property string section
            width: ListView.view ? ListView.view.width - Theme.spacing.xl * 2 : 0
            topPadding: Theme.spacing.l
            bottomPadding: Theme.spacing.s
            role: "headline"
            text: section
        }

        delegate: Item {
            id: entry
            required property var model
            required property int index
            width: list.width - list.leftMargin - list.rightMargin
            height: row.implicitHeight
            Text {
                id: time
                textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
                width: 56
                anchors.verticalCenter: parent.verticalCenter
                text: entry.model.timeLabel
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.font.caption
            }
            TrackRow {
                id: row
                anchors.left: time.right
                anchors.right: remove.left
                anchors.rightMargin: Theme.spacing.xs
                track: entry.model
                showAlbum: true
                current: PlayerBridge.hasTrack && PlayerBridge.track.videoId === entry.model.videoId
                onPlay: history.playAt(entry.index)
                onMenuRequested: (x, y) => {
                    entryMenu.index = entry.index
                    entryMenu.track = history.get(entry.index)
                    entryMenu.popup(row, x, y)
                }
                onArtistClicked: (id) => page.router.go("artist", { channelId: id })
                onAlbumClicked: (id) => page.router.go("album", { browseId: id })
            }
            IconButton {
                id: remove
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                width: 32
                height: 32
                iconSize: 16
                iconName: "close"
                toolTip: qsTr("Remove from history")
                onClicked: history.remove(entry.index)
            }
        }

        EmptyState {
            objectName: "historyEmpty"
            anchors.centerIn: parent
            anchors.verticalCenterOffset: -64
            visible: history.count === 0 && !history.loading
            iconName: "history"
            title: history.error !== "" ? qsTr("History isn't available") : qsTr("Nothing played yet")
            body: history.error !== "" ? history.error : qsTr("Songs you play show up here, grouped by day.")
            actionText: history.error !== "" ? qsTr("Try again") : qsTr("Find something to play")
            onActionClicked: history.error !== "" ? history.reload() : page.router.go("home", {})
        }
    }

    ContextMenu {
        id: entryMenu
        property int index: -1
        property var track: ({})
        MenuItem { text: qsTr("Play from here"); iconName: "play"; onTriggered: history.playAt(entryMenu.index) }
        MenuItem { text: qsTr("Play next"); iconName: "queue"; onTriggered: { queue.playNext([entryMenu.track]); page.toast(qsTr("Playing next")) } }
        MenuItem { text: qsTr("Add to queue"); iconName: "add"; onTriggered: { queue.addToQueue([entryMenu.track]); page.toast(qsTr("Added to queue")) } }
        MenuItem { text: qsTr("Start radio"); iconName: "radio"; onTriggered: EngineBridge.playRadio(entryMenu.track.videoId) }
        MenuSeparator {}
        MenuItem { text: qsTr("Remove from history"); iconName: "close"; onTriggered: history.remove(entryMenu.index) }
    }

    Dialog {
        id: confirmClear
        title: qsTr("Clear all listening history?")
        acceptText: qsTr("Clear history")
        destructive: true
        Label {
            width: 420
            wrapMode: Text.Wrap
            text: qsTr("Every recorded play on this computer is deleted, including backup copies. This can't be undone.")
        }
        onAccepted: history.clearAll()
    }
}
