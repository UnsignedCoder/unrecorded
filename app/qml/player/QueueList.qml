pragma ComponentBehavior: Bound
import QtQuick
import YtmDesktop

// The play queue as a list (7.3), used by the queue drawer and Now Playing's Up next tab.
// Drag a row by its handle to reorder: the other rows slide out of the way while you drag, a
// translucent ghost of the row follows the pointer, and on release the row settles into its new
// place (ADR-0153). Remove with the close button, double-click or Enter to play, Ctrl+Up/Down to
// move from the keyboard (animated the same way). Edits go straight to QueueListModel, which
// reports them as moves/removals/insertions so the list can animate them.
ListView {
    id: list
    Accessible.role: Accessible.List
    Accessible.name: qsTr("Queue")
    property alias queueModel: queue
    /** The drag state (exposed for tests). */
    property alias reorder: dragState
    /** The keyboard-move and displaced animations (tests read their durations). */
    property alias moveAnimation: moveAnim
    property alias displacedAnimation: displacedAnim
    readonly property real rowHeight: 56
    clip: true
    spacing: 2
    boundsBehavior: Flickable.StopAtBounds
    model: QueueListModel { id: queue }
    currentIndex: queue.currentIndex
    // Keep the playing track in view when the queue opens or the track changes.
    onCountChanged: if (queue.currentIndex >= 0 && !dragState.dragging) positionViewAtIndex(queue.currentIndex, ListView.Contain)
    Component.onCompleted: if (queue.currentIndex >= 0) positionViewAtIndex(queue.currentIndex, ListView.Beginning)
    Connections {
        target: queue
        function onRefreshed() { if (queue.currentIndex >= 0 && !dragState.dragging && !list.dropping) list.positionViewAtIndex(queue.currentIndex, ListView.Contain) }
    }

    DragReorder {
        id: dragState
        pitch: list.rowHeight + list.spacing
        count: list.count
        onMoveRequested: (from, to) => list.commitDrop(from, to)
    }
    /** True while a drop is being committed: the rows are already where they belong, so nothing animates. */
    property bool dropping: false
    /** Where the ghost was when it was let go (content coordinates), for the settle animation. */
    property real dropGhostY: 0

    /** Commits a drag: the model moves one row, then that row settles from the ghost into its slot. */
    function commitDrop(from, to) {
        queue.move(from, to)
        list.forceLayout()
        const moved = list.itemAtIndex(to)
        if (moved)
            moved["settleFrom"](dropGhostY - moved.y)
    }

    // Keyboard moves, removals and insertions animate; a drop doesn't (it already looks right).
    move: Transition {
        enabled: !list.dropping
        NumberAnimation { id: moveAnim; property: "y"; duration: Theme.motion.list; easing.type: Easing.OutCubic }
    }
    moveDisplaced: Transition {
        enabled: !list.dropping
        NumberAnimation { property: "y"; duration: Theme.motion.list; easing.type: Easing.OutCubic }
    }
    add: Transition {
        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.list }
        NumberAnimation { property: "scale"; from: 0.96; to: 1; duration: Theme.motion.list; easing.type: Easing.OutCubic }
    }
    remove: Transition {
        NumberAnimation { property: "opacity"; to: 0; duration: Theme.motion.list }
    }
    displaced: Transition {
        NumberAnimation { id: displacedAnim; property: "y"; duration: Theme.motion.list; easing.type: Easing.OutCubic }
    }

    delegate: Item {
        id: row
        required property int index
        required property var model
        width: list.width
        height: list.rowHeight
        z: settle.running ? 2 : 0
        // The dragged row leaves a gap where it will land; its ghost follows the pointer instead.
        opacity: dragState.isDragged(row.index) ? 0 : 1
        transform: Translate {
            id: shift
            y: dragState.offsetFor(row.index) + row.settleY
            Behavior on y {
                enabled: !list.dropping && !settle.running
                NumberAnimation { duration: Theme.motion.list; easing.type: Easing.OutCubic }
            }
        }
        /** Extra offset while settling after a drop (animates to 0). */
        property real settleY: 0
        function settleFrom(dy) {
            settle.stop()
            settleY = dy
            settle.start()
        }
        NumberAnimation { id: settle; target: row; property: "settleY"; to: 0; duration: Theme.motion.list; easing.type: Easing.OutCubic }

        TrackRow {
            id: trackRow
            anchors.fill: parent
            anchors.rightMargin: 36
            anchors.leftMargin: 28
            track: row.model
            current: row.index === queue.currentIndex
            showAlbum: false
            onPlay: queue.playIndex(row.index)
            onArtistClicked: (id) => PlayerUi.openArtist(id, "")
            // Keyboard reordering and removal (9.8); focus follows the moved row. The model reports
            // a move, so the row slides (the `move` transition) instead of the list rebuilding.
            onMoveRequested: (delta) => {
                const to = row.index + delta
                if (to < 0 || to >= list.count) return
                queue.move(row.index, to)
                list.forceLayout()
                const moved = list.itemAtIndex(to)
                if (moved) moved["focusRow"]()
            }
            onRemoveRequested: if (row.index !== queue.currentIndex) queue.remove(row.index)
            Accessible.description: qsTr("Enter plays. Ctrl+Up or Ctrl+Down moves it, Delete removes it.")
        }
        function focusRow() { trackRow.forceActiveFocus(Qt.TabFocusReason) }
        // Drag handle: vertical drags only; positions are in the list's content coordinates.
        Icon {
            id: handle
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            name: "drag"
            size: 18
            color: dragArea.containsMouse || dragState.from === row.index ? Theme.textPrimary : Theme.textDisabled
            Behavior on color { ColorAnimation { duration: Theme.motion.fast } }
            Accessible.role: Accessible.Button
            Accessible.name: qsTr("Reorder %1").arg(row.model.title || "")
            MouseArea {
                id: dragArea
                anchors.fill: parent
                anchors.margins: -6
                hoverEnabled: true
                cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                preventStealing: true
                onPressed: (mouse) => dragState.begin(row.index, mapToItem(list.contentItem, mouse.x, mouse.y).y)
                onPositionChanged: (mouse) => {
                    if (!pressed) return
                    dragState.update(mapToItem(list.contentItem, mouse.x, mouse.y).y)
                    // Auto-scroll near the edges.
                    const v = mapToItem(list, mouse.x, mouse.y)
                    if (v.y < 24) list.contentY = Math.max(list.originY, list.contentY - 12)
                    else if (v.y > list.height - 24) list.contentY = Math.min(list.contentHeight + list.originY - list.height, list.contentY + 12)
                }
                onReleased: {
                    // The model move and the reset of every row's offset happen in one go, unanimated.
                    list.dropping = true
                    list.dropGhostY = dragState.ghostY
                    dragState.finish()
                    list.dropping = false
                }
                onCanceled: dragState.cancel()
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
    }

    // The ghost: a translucent copy of the dragged row that follows the pointer. One item for the
    // whole list (not one per row), drawn above the rows; no layers or effects.
    Item {
        id: ghost
        parent: list.contentItem
        objectName: "queueGhost"
        visible: dragState.ghostVisible
        z: 10
        x: 0
        y: dragState.ghostY
        width: list.width
        height: list.rowHeight
        opacity: 0.85
        scale: visible ? 1.02 : 1
        Behavior on scale { NumberAnimation { duration: Theme.motion.fast; easing.type: Easing.OutCubic } }
        readonly property var track: dragState.from >= 0 ? queue.get(dragState.from) : ({})
        Rectangle {
            anchors.fill: parent
            radius: Theme.radius.m
            color: Theme.acrylicRaised
            border.color: Theme.hairline
        }
        Rectangle { // soft shadow: a darker, offset tile (cheap; no blur per frame)
            anchors.fill: parent
            anchors.topMargin: 4
            anchors.bottomMargin: -4
            z: -1
            radius: Theme.radius.m
            color: Theme.shadow
            opacity: 0.6
        }
        Icon {
            anchors.left: parent.left
            anchors.leftMargin: 0
            anchors.verticalCenter: parent.verticalCenter
            name: "drag"
            size: 18
            color: Theme.textPrimary
        }
        TrackRow {
            anchors.fill: parent
            anchors.rightMargin: 36
            anchors.leftMargin: 28
            track: ghost.track
            showAlbum: false
            enabled: false
            Accessible.ignored: true
        }
    }
}
