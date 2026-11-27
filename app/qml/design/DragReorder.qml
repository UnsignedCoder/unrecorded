import QtQuick

// Drag-to-reorder state for a vertical list (ADR-0153), shared by the queue and owned-playlist
// editing. The model isn't touched while dragging: rows slide out of the way visually
// (offsetFor), a ghost of the dragged row follows the pointer, and one move is committed on drop.
//
//   begin(index, y)   pointer pressed on a row's handle (y in the list's content coordinates)
//   update(y)         pointer moved: recomputes the target and the ghost position
//   finish()          pointer released: emits moveRequested(from, to) if the row moved
//   cancel()          drag cancelled (focus lost, Esc): nothing moves
//
// Rows bind `transform: Translate { y: reorder.offsetFor(index) }` with a Behavior on y
// (Theme.motion.list) and hide themselves while `reorder.isDragged(index)`; the ghost binds
// `visible: reorder.ghostVisible` and `y: reorder.ghostY`.
QtObject {
    id: reorder
    /** Distance between two rows' tops (row height + spacing). */
    property real pitch: 58
    /** Number of rows (targets are clamped to it). */
    property int count: 0
    /** Pixels the pointer must travel before a press becomes a drag (a click stays a click). */
    property real threshold: 4

    /** Row being dragged (-1 = none). */
    property int from: -1
    /** Index the dragged row would land at. */
    property int to: -1
    /** True once the pointer has moved past `threshold`: the ghost shows and rows make room. */
    property bool moved: false
    /** Top of the ghost, in the list's content coordinates. */
    property real ghostY: 0
    /** The ghost's offset from the pointer (where the row was grabbed). */
    property real grabOffset: 0
    /** Pointer y at the press. */
    property real startY: 0

    readonly property bool dragging: from >= 0
    readonly property bool ghostVisible: from >= 0 && moved

    /** A drop that changes the order (never emitted for a click or a drop in place). */
    signal moveRequested(int from, int to)

    function begin(index, y) {
        if (index < 0 || index >= count)
            return
        from = index
        to = index
        startY = y
        grabOffset = y - index * pitch
        ghostY = index * pitch
        moved = false
    }
    function update(y) {
        if (from < 0)
            return
        if (!moved && Math.abs(y - startY) < threshold)
            return
        moved = true
        ghostY = y - grabOffset
        // The target is the slot under the ghost's centre.
        to = Math.max(0, Math.min(count - 1, Math.floor((ghostY + pitch / 2) / pitch)))
    }
    /** Ends the drag; returns {from, to} of the committed move, or null. */
    function finish() {
        const result = from >= 0 && moved && to !== from ? { from: from, to: to } : null
        reset()
        if (result)
            moveRequested(result.from, result.to)
        return result
    }
    function cancel() { reset() }
    function reset() {
        from = -1
        to = -1
        moved = false
    }

    /** True for the row whose ghost is being dragged (it leaves a gap where it would land). */
    function isDragged(index) { return moved && index === from }
    /** How far row Index slides to make room for the dragged row (0 when not dragging). */
    function offsetFor(index) {
        if (from < 0 || !moved || index === from)
            return 0
        if (from < to && index > from && index <= to)
            return -pitch
        if (from > to && index >= to && index < from)
            return pitch
        return 0
    }
}
