import QtQuick
import YtmDesktop

// The queue sheet (14.6.5, MOBILE_UX.md "Queue (bottom sheet)"): a bottom sheet over Now Playing
// (or the mini player) that opens at half height and drags to full. The header says "Up next",
// what the queue plays from (a link back to it) and offers Clear (with Undo). Rows play on tap,
// reorder by dragging their handle (the desktop's DragReorder: the others slide aside, a lifted
// copy follows the finger, one move on release), and swipe left to remove (with Undo). Every
// gesture has a twin: the row's `a11yActions` (Move up, Move down, Play next, Remove) for
// TalkBack, and Ctrl+Up / Ctrl+Down / Delete on a keyboard.
MBottomSheet {
    id: sheet
    /** The player (MPlayerSource or the demo stand-in): its queue members do the edits. */
    property var player: null
    readonly property alias list: list
    readonly property alias reorder: dragState
    /** Title lines per row: two once the font is scaled up (rows never clip). */
    readonly property int titleLines: MobilePlatform.fontScale > 1 ? 2 : 1
    readonly property real rowHeight: Math.max(MTokens.rowSong, titleLines * MTokens.lineHeight("titleSmall") + MTokens.lineHeight("body") + 2 * MTokens.space.s)

    /** A snackbar with an action (the shell's). */
    signal toast(string text, string actionText, var action)
    /** "Playing from …" was tapped: the shell closes the player layers and opens it. */
    signal contextRequested()
    signal menuRequested(var track, Item anchor)

    title: qsTr("Up next")
    fillsHeight: true

    function openAt(origin) {
        open(origin)
        Qt.callLater(() => {
            if (sheet.player && sheet.player.queueCurrent >= 0)
                list.positionViewAtIndex(sheet.player.queueCurrent, ListView.Beginning)
        })
    }
    /** Removes row i and offers Undo. */
    function removeAt(i) {
        if (!player || i === player.queueCurrent)
            return
        const removed = player.queueRemove(i)
        if (!removed)
            return
        MobilePlatform.haptic("confirm")
        toast(qsTr("Removed %1").arg(removed.track.title || qsTr("the song")), qsTr("Undo"), () => sheet.player.queueRestore(removed))
    }
    /** Moves row i by delta (TalkBack, keyboard); focus follows the row. */
    function moveBy(i, delta) {
        const to = i + delta
        if (!player || to < 0 || to >= list.count)
            return
        player.queueMove(i, to)
        list.forceLayout()
        Qt.callLater(() => {
            const moved = list.itemAtIndex(to)
            if (moved)
                moved.focusRow()
        })
    }
    /** Moves row i to right after the playing one. */
    function playNext(i) {
        if (!player || i === player.queueCurrent)
            return
        const to = i > player.queueCurrent ? player.queueCurrent + 1 : player.queueCurrent
        player.queueMove(i, to)
        toast(qsTr("Plays next"), "", null)
    }
    function clearQueue() {
        if (!player || player.queueCount <= 1)
            return
        const cleared = player.queueClear()
        toast(qsTr("Queue cleared"), qsTr("Undo"), () => sheet.player.queueRestoreAll(cleared))
    }

    // --- Header: "Up next", Clear, and what it plays from ---
    Item {
        id: header
        width: parent.width
        height: headerColumn.implicitHeight + MTokens.space.s
        Column {
            id: headerColumn
            x: MTokens.space.l
            width: parent.width - MTokens.space.l - MTokens.space.xs
            Item {
                width: parent.width
                height: Math.max(MTokens.touchTarget, heading.implicitHeight)
                MText {
                    id: heading
                    anchors.left: parent.left
                    anchors.right: clearButton.left
                    anchors.verticalCenter: parent.verticalCenter
                    role: "title"
                    text: qsTr("Up next")
                    Accessible.role: Accessible.Heading
                    Accessible.name: text
                    Accessible.ignored: false
                }
                MButton {
                    id: clearButton
                    objectName: "queueClear"
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    variant: "text"
                    iconName: "remove"
                    text: qsTr("Clear")
                    enabled: sheet.player !== null && sheet.player.queueCount > 1
                    Accessible.name: qsTr("Clear queue")
                    onClicked: sheet.clearQueue()
                }
            }
            // "Playing from <context>": a link back to the playlist, album or artist.
            MButton {
                id: contextLink
                objectName: "queueContext"
                visible: sheet.player !== null && sheet.player.contextLabel !== ""
                x: -MTokens.space.l // the icon lines up with the heading; the touch target overhangs
                width: Math.min(implicitWidth, parent.width + MTokens.space.l)
                variant: "text"
                iconName: sheet.player && sheet.player.contextOpenable ? "arrow-forward" : ""
                contentColor: Theme.textSecondary
                enabled: sheet.player !== null && sheet.player.contextOpenable
                text: sheet.player ? sheet.player.contextLabel : ""
                Accessible.role: enabled ? Accessible.Link : Accessible.StaticText
                onClicked: sheet.contextRequested()
            }
        }
    }

    ListView {
        id: list
        objectName: "queueList"
        width: parent.width
        height: sheet.contentArea.height - header.height
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        model: sheet.player ? sheet.player.queueModel : null
        interactive: !dragState.dragging
        Accessible.role: Accessible.List
        Accessible.name: qsTr("Queue")
        // The last row clears the gesture bar.
        footer: Item { width: 1; height: MTokens.space.l }
        displaced: Transition {
            enabled: !list.dropping
            NumberAnimation { property: "y"; duration: Theme.motion.list; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.standard }
        }
        move: Transition {
            enabled: !list.dropping
            NumberAnimation { property: "y"; duration: Theme.motion.list; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.standard }
        }
        add: Transition {
            NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.list }
        }
        /** True while a drop is committed: the rows are already where they belong. */
        property bool dropping: false

        DragReorder {
            id: dragState
            pitch: sheet.rowHeight
            count: list.count
            threshold: MTokens.dragThreshold
            onMoveRequested: (from, to) => {
                list.dropping = true
                sheet.player.queueMove(from, to)
                list.forceLayout()
                list.dropping = false
            }
        }

        delegate: MSwipeRow {
            id: swipe
            required property int index
            required property var model
            readonly property bool isCurrent: index === (sheet.player ? sheet.player.queueCurrent : -1)
            width: list.width
            height: sheet.rowHeight
            swipeEnabled: !isCurrent && !dragState.dragging
            removeText: qsTr("Remove")
            // The dragged row leaves a gap where it will land; the lifted copy follows the finger.
            opacity: dragState.isDragged(index) ? 0 : 1
            z: dragState.from === index ? 2 : 0
            transform: Translate {
                y: dragState.offsetFor(swipe.index)
                Behavior on y {
                    enabled: !list.dropping
                    NumberAnimation { duration: Theme.motion.list; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.standard }
                }
            }
            onRemoveRequested: sheet.removeAt(index)
            function focusRow() { queueRow.forceActiveFocus(Qt.TabFocusReason) }

            MQueueRow {
                id: queueRow
                objectName: "queueRow_" + swipe.index
                width: swipe.width
                height: swipe.height
                index: swipe.index
                count: list.count
                current: swipe.isCurrent
                title: swipe.model.title || ""
                artistsText: swipe.model.artistsText || ""
                durationLabel: swipe.model.durationLabel || ""
                thumbnail: swipe.model.thumbnail || ""
                tint: swipe.model.tint !== undefined && swipe.model.tint !== "" ? swipe.model.tint : Theme.surface
                titleLines: sheet.titleLines
                onPlayRequested: sheet.player.playQueueIndex(swipe.index)
                onMoveRequested: delta => sheet.moveBy(swipe.index, delta)
                onPlayNextRequested: sheet.playNext(swipe.index)
                onRemoveRequested: swipe.remove()
                onMenuRequested: anchor => sheet.menuRequested(sheet.player.queueTrack(swipe.index), anchor)
                onDragStarted: y => dragState.begin(swipe.index, queueRow.handle.mapToItem(list.contentItem, 0, y).y)
                onDragMoved: y => {
                    const wasMoved = dragState.moved
                    dragState.update(queueRow.handle.mapToItem(list.contentItem, 0, y).y)
                    if (!wasMoved && dragState.moved)
                        MobilePlatform.haptic("gestureStart")
                    // Near the edges the list scrolls along.
                    const v = queueRow.handle.mapToItem(list, 0, y).y
                    if (v < MTokens.touchTarget)
                        list.contentY = Math.max(list.originY, list.contentY - 12)
                    else if (v > list.height - MTokens.touchTarget)
                        list.contentY = Math.min(list.originY + Math.max(0, list.contentHeight - list.height), list.contentY + 12)
                }
                onDragEnded: {
                    if (dragState.moved)
                        MobilePlatform.haptic("gestureEnd")
                    dragState.finish()
                }
                onDragCancelled: dragState.cancel()
            }
            // TalkBack and keyboards: the row's own actions (its Remove animates the swipe out first).
            a11yActions: queueRow.a11yActions
        }

        // The lifted copy of the dragged row.
        Item {
            id: ghost
            objectName: "queueGhost"
            parent: list.contentItem
            visible: dragState.ghostVisible
            z: 10
            y: dragState.ghostY
            width: list.width
            height: sheet.rowHeight
            readonly property var track: dragState.from >= 0 && sheet.player ? sheet.player.queueTrack(dragState.from) : ({})
            Rectangle {
                anchors.fill: parent
                anchors.topMargin: 4
                anchors.bottomMargin: -4
                radius: MTokens.radius.s
                color: Theme.shadow
                opacity: 0.5
            }
            MQueueRow {
                anchors.fill: parent
                enabled: false
                Accessible.ignored: true
                title: ghost.track.title || ""
                artistsText: ghost.track.artistsText || ""
                durationLabel: ghost.track.durationLabel || ""
                thumbnail: ghost.track.thumbnail || ""
                tint: ghost.track.tint !== undefined && ghost.track.tint !== "" ? ghost.track.tint : Theme.surface
                titleLines: sheet.titleLines
                current: dragState.from === (sheet.player ? sheet.player.queueCurrent : -1)
            }
        }
        MText {
            anchors.centerIn: parent
            width: parent.width - 2 * MTokens.space.xl
            visible: list.count === 0
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            maximumLineCount: 4
            secondary: true
            text: qsTr("Nothing queued. Play a song, album or radio to fill it.")
        }
    }
}
