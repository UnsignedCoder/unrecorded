import QtQml
import QtQuick
import YtmDesktop

// History (7.10): what you listened to, newest first, grouped by day. Read from the local
// listening history (HistoryRecorder, listening.db), so it works signed out and offline.
// Per-entry remove and clear-all use the engine's residue-free deletes. A row plays the history
// from there; its menu is the shared TrackMenu (7.11: play next, add to queue, radio, ...).
Item {
    id: page
    required property var router
    signal toast(string text)

    HistoryModel {
        id: history
        onDeleted: (ok, message) => page.toast(message)
        onImportFinished: (ok, message) => page.toast(message)
    }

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
        // 5.9.6: the one-time import of YouTube Music's own history. Only on a click; the rows stay
        // apart from plays and never count towards stats or Liner Notes (ADR-0120).
        Row {
            objectName: "historyImport"
            spacing: Theme.spacing.m
            visible: history.importState !== "unavailable" && EngineBridge.signedIn
            Button {
                objectName: "historyImportButton"
                visible: history.importState !== "done"
                enabled: history.importState !== "running"
                variant: "tonal"
                iconName: "history"
                text: history.importState === "interrupted" ? qsTr("Finish importing YouTube Music history") : qsTr("Import YouTube Music history (one time)")
                Accessible.name: text
                onClicked: history.importFromYouTube()
            }
            Label {
                anchors.verticalCenter: parent.verticalCenter
                secondary: true
                role: "caption"
                text: history.importState === "running" ? qsTr("Importing…")
                    : history.importState === "done" ? qsTr("%1 songs imported from YouTube Music, kept apart and not counted in stats").arg(history.importedCount)
                    : qsTr("Copies the list once. It has no play times, so it isn't counted in stats")
            }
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
                current: PlayerBridge.videoId !== "" && PlayerBridge.videoId === entry.model.videoId
                onPlay: history.playAt(entry.index)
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
