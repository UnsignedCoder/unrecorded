import QtQuick
import YtmDesktop

// The play queue as a list (7.3), used by the queue drawer and Now Playing's Up next tab.
// Drag a row by its handle to reorder (an insertion line shows where it lands), remove with
// the close button, double-click or Enter to play. Edits go straight to QueueListModel.
ListView {
    id: list
    Accessible.role: Accessible.List
    Accessible.name: qsTr("Queue")
    property alias queueModel: queue
    clip: true
    spacing: 2
    boundsBehavior: Flickable.StopAtBounds
    model: QueueListModel { id: queue }
    currentIndex: queue.currentIndex
    // Keep the playing track in view when the queue opens or the track changes.
    onCountChanged: if (queue.currentIndex >= 0) positionViewAtIndex(queue.currentIndex, ListView.Contain)
    Component.onCompleted: if (queue.currentIndex >= 0) positionViewAtIndex(queue.currentIndex, ListView.Beginning)
    Connections {
        target: queue
        function onRefreshed() { if (queue.currentIndex >= 0 && !list.dragging) list.positionViewAtIndex(queue.currentIndex, ListView.Contain) }
    }

    /** Row being dragged (-1 = none) and the index it would move to. */
    property int dragFrom: -1
    property int dragTo: -1

    delegate: Item {
        id: row
        required property int index
        required property var model
        width: list.width
        height: 56
        opacity: list.dragFrom === index ? 0.5 : 1.0

        TrackRow {
            anchors.fill: parent
            anchors.rightMargin: 36
            anchors.leftMargin: 28
            track: row.model
            current: row.index === queue.currentIndex
            showAlbum: false
            onPlay: queue.playIndex(row.index)
            onArtistClicked: (id) => PlayerUi.openArtist(id, "")
            // Keyboard reordering and removal (9.8); focus follows the moved row.
            onMoveRequested: (delta) => {
                const to = row.index + delta
                if (to < 0 || to >= list.count) return
                queue.move(row.index, to)
                Qt.callLater(() => { const moved = list.itemAtIndex(to); if (moved) moved.children[0].forceActiveFocus(Qt.TabFocusReason) })
            }
            onRemoveRequested: if (row.index !== queue.currentIndex) queue.remove(row.index)
            Accessible.description: qsTr("Enter plays. Ctrl+Up or Ctrl+Down moves it, Delete removes it.")
        }
        // Drag handle: vertical drags only; the drop index is computed against the list.
        Icon {
            id: handle
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            name: "drag"
            size: 18
            color: dragArea.containsMouse || list.dragFrom === row.index ? Theme.textPrimary : Theme.textDisabled
            Accessible.role: Accessible.Button
            Accessible.name: qsTr("Reorder %1").arg(row.model.title || "")
            MouseArea {
                id: dragArea
                anchors.fill: parent
                anchors.margins: -6
                hoverEnabled: true
                cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                preventStealing: true
                onPressed: { list.dragFrom = row.index; list.dragTo = row.index }
                onPositionChanged: (mouse) => {
                    if (!pressed) return
                    const p = mapToItem(list.contentItem, mouse.x, mouse.y)
                    const at = list.indexAt(10, p.y)
                    list.dragTo = at < 0 ? (p.y < 0 ? 0 : list.count - 1) : at
                    // Auto-scroll near the edges.
                    const v = mapToItem(list, mouse.x, mouse.y)
                    if (v.y < 24) list.contentY = Math.max(list.originY, list.contentY - 12)
                    else if (v.y > list.height - 24) list.contentY = Math.min(list.contentHeight + list.originY - list.height, list.contentY + 12)
                }
                onReleased: {
                    if (list.dragFrom >= 0 && list.dragTo >= 0 && list.dragTo !== list.dragFrom)
                        queue.move(list.dragFrom, list.dragTo)
                    list.dragFrom = -1
                    list.dragTo = -1
                }
                onCanceled: { list.dragFrom = -1; list.dragTo = -1 }
            }
        }
        IconButton {
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            width: 32; height: 32
            iconName: "close"
            iconSize: 16
            visible: row.index !== queue.currentIndex
            toolTip: qsTr("Remove from queue")
            focusPolicy: Qt.NoFocus // Delete on the row (9.8)
            onClicked: queue.remove(row.index)
        }
        // Insertion line: above the target when moving up, below it when moving down.
        Rectangle {
            visible: list.dragFrom >= 0 && list.dragTo === row.index && list.dragTo !== list.dragFrom
            width: parent.width
            height: 2
            color: Theme.accent
            y: list.dragTo < list.dragFrom ? -1 : parent.height - 1
        }
    }
}
