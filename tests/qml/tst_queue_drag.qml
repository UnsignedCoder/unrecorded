import QtQuick
import QtTest
import YtmDesktop

// Drag-to-reorder (ADR-0153): rows slide out of the way while dragging (no model change until
// the drop), the ghost exists only while a drag is under way, a drop commits exactly one move,
// a click or a drop in place commits nothing, and keyboard moves animate through the model.
TestCase {
    id: tc
    name: "QueueDrag"
    width: 500
    height: 600
    visible: true
    when: windowShown

    ListModel { id: rows }
    function fill(n) {
        rows.clear()
        for (let i = 0; i < n; ++i)
            rows.append({ title: "Song " + i })
    }
    function titles() {
        const out = []
        for (let i = 0; i < rows.count; ++i)
            out.push(rows.get(i).title)
        return out
    }

    // A list wired exactly like QueueList: the helper's offsets on each row, one ghost, move on drop.
    Component {
        id: listComp
        ListView {
            id: view
            width: 400
            height: 500
            spacing: 2
            model: rows
            property alias reorder: helper
            property int moves: 0
            DragReorder {
                id: helper
                pitch: 58
                count: view.count
                onMoveRequested: (from, to) => { rows.move(from, to, 1); view.moves += 1 }
            }
            delegate: Rectangle {
                required property int index
                required property string title
                width: 400
                height: 56
                opacity: helper.isDragged(index) ? 0 : 1
                transform: Translate { y: helper.offsetFor(index) }
            }
        }
    }

    function test_rowsMakeRoomWithoutTouchingTheModel() {
        fill(6)
        const view = createTemporaryObject(listComp, tc)
        const r = view.reorder
        r.begin(1, 1 * 58 + 20)           // grab row 1, 20 px into it
        verify(!r.ghostVisible, "a press alone shows no ghost")
        r.update(1 * 58 + 22)             // under the threshold: still a click
        verify(!r.ghostVisible)
        r.update(3 * 58 + 20)             // drag down two rows
        verify(r.ghostVisible, "the ghost appears once the pointer moves")
        compare(r.to, 3)
        compare(r.ghostY, 3 * 58)         // follows the pointer, keeping the grab point
        compare(titles(), ["Song 0", "Song 1", "Song 2", "Song 3", "Song 4", "Song 5"], "model unchanged mid-drag")
        // Rows 2 and 3 slide up into the gap; others stay; the dragged row is hidden.
        compare(r.offsetFor(0), 0)
        compare(r.offsetFor(2), -58)
        compare(r.offsetFor(3), -58)
        compare(r.offsetFor(4), 0)
        verify(r.isDragged(1))
        // Dragging back up past the start reverses the direction.
        r.update(0 * 58 + 5)
        compare(r.to, 0)
        compare(r.offsetFor(0), 58)
        compare(r.offsetFor(2), 0)
        // Beyond the ends: clamped.
        r.update(-500)
        compare(r.to, 0)
        r.update(5000)
        compare(r.to, 5)
        r.update(3 * 58 + 20)
        const committed = r.finish()
        compare(committed.from, 1)
        compare(committed.to, 3)
        compare(view.moves, 1, "one move on drop")
        compare(titles(), ["Song 0", "Song 2", "Song 3", "Song 1", "Song 4", "Song 5"])
        verify(!r.ghostVisible, "the ghost is gone after the drop")
        verify(!r.dragging)
        for (let i = 0; i < 6; ++i)
            compare(r.offsetFor(i), 0, "every row back to its natural place")
    }

    function test_clickAndDropInPlaceCommitNothing() {
        fill(4)
        const view = createTemporaryObject(listComp, tc)
        const r = view.reorder
        r.begin(2, 2 * 58 + 10)
        compare(r.finish(), null, "a click isn't a move")
        r.begin(2, 2 * 58 + 10)
        r.update(2 * 58 + 30)              // moved, but still over its own slot
        verify(r.ghostVisible)
        compare(r.finish(), null)
        compare(view.moves, 0)
        r.begin(0, 10)
        r.update(200)
        r.cancel()                         // focus lost / Esc
        verify(!r.ghostVisible)
        compare(view.moves, 0)
        compare(titles(), ["Song 0", "Song 1", "Song 2", "Song 3"])
        r.begin(9, 0)                      // out of range: ignored
        verify(!r.dragging)
    }

    // The real queue list: builds without an engine, the ghost starts hidden, and it uses the
    // shared helper with its row pitch.
    Component { id: queueComp; QueueList { width: 380; height: 400 } }
    function test_queueListGhostLifetime() {
        const q = createTemporaryObject(queueComp, tc)
        verify(q)
        compare(q.reorder.pitch, q.rowHeight + q.spacing)
        let ghost = null
        for (let i = 0; i < q.contentItem.children.length; ++i)
            if (q.contentItem.children[i].objectName === "queueGhost") ghost = q.contentItem.children[i]
        verify(ghost, "one ghost item in the list")
        verify(!ghost.visible, "no ghost without a drag")
        verify(!q.dropping)
    }

    // Keyboard moves (Ctrl+Up/Down) go through the model as a move: the ListView's `move`
    // transition animates them with Theme.motion.list, and nothing animates with motion off.
    function test_moveTransitionsReadTheListToken() {
        const q = createTemporaryObject(queueComp, tc)
        compare(q.moveAnimation.duration, Theme.motion.list)
        compare(q.displacedAnimation.duration, Theme.motion.list)
        AppSettings.setValue("ui.motion.enabled", false)
        compare(q.moveAnimation.duration, 0)
        AppSettings.setValue("ui.motion.enabled", true)
        verify(q.moveAnimation.duration > 0)
    }
}
