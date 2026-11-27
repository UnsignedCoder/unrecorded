import QtQuick
import YtmDesktop

// Middle-button autoscroll, as in browsers (UI polish 2026-11-27): a middle press over anything
// that scrolls vertically drops an anchor; the further the pointer moves above or below it, the
// faster the page scrolls. Press-drag-release scrolls while held; a quick click (no drag) keeps
// scrolling until the next click or Esc. Left and right clicks pass straight through while idle.
//
// Fill the window with it and put it above the pages (below dialogs and the splash).
Item {
    id: root
    /** Where to look for scrollable items (the window's content). */
    property Item scope: parent
    /** Scrolling now. */
    readonly property bool active: target !== null
    /** The Flickable being scrolled. */
    property Item target: null
    /** Sticky mode: released without dragging, so it scrolls until the next click. */
    property bool sticky: false

    property point anchorPoint: Qt.point(0, 0)
    property point pointer: Qt.point(0, 0)
    property double pressedAt: 0
    property bool dragged: false

    /** No scrolling within this many pixels of the anchor. */
    readonly property real deadZone: 12

    /** The innermost visible Flickable under (x, y) that can scroll vertically, or null. */
    function scrollableAt(x, y) {
        let item = root.scope
        let found = null
        // Walk down to the topmost item under the point (skipping this layer), remembering the
        // innermost vertical Flickable on the way.
        while (item) {
            if (root.canScrollVertically(item))
                found = item
            item = root.topChildAt(item, x, y)
        }
        return found
    }
    /** Like Item.childAt, but never this layer: the visible child under (x, y) with the highest z. */
    function topChildAt(parentItem, x, y) {
        let best = null
        const kids = parentItem.children
        for (let i = 0; i < kids.length; ++i) {
            const c = kids[i]
            if (c === root || !c.visible || c.opacity <= 0 || !c.enabled)
                continue
            const p = c.mapFromItem(root, x, y)
            if (p.x < 0 || p.y < 0 || p.x >= c.width || p.y >= c.height)
                continue
            if (!best || c.z >= best.z)
                best = c
        }
        return best
    }
    function canScrollVertically(item) {
        if (!item.visible || typeof item.contentY !== "number" || typeof item.flickableDirection === "undefined")
            return false
        if (item.interactive === false || item.flickableDirection === Flickable.HorizontalFlick)
            return false
        if (typeof item.orientation !== "undefined" && item.orientation === ListView.Horizontal)
            return false
        return item.contentHeight > item.height + 1
    }
    function stop() {
        target = null
        sticky = false
    }

    // Idle: catches only the middle button. Active: catches every button (the click that ends
    // sticky mode is consumed, as browsers do) and tracks the pointer without a button held.
    MouseArea {
        id: catcher
        anchors.fill: parent
        acceptedButtons: Qt.MiddleButton
        preventStealing: true
        onPressed: (mouse) => {
            const t = root.scrollableAt(mouse.x, mouse.y)
            if (!t) {
                mouse.accepted = false // nothing to scroll: let other middle-button handlers have it
                return
            }
            if (typeof t.cancelFlick === "function")
                t.cancelFlick()
            root.anchorPoint = Qt.point(mouse.x, mouse.y)
            root.pointer = root.anchorPoint
            root.pressedAt = Date.now()
            root.dragged = false
            root.sticky = false
            root.target = t
        }
        onPositionChanged: (mouse) => {
            root.pointer = Qt.point(mouse.x, mouse.y)
            if (Math.abs(mouse.y - root.anchorPoint.y) > 6)
                root.dragged = true
        }
        onReleased: (mouse) => {
            if (!root.active || mouse.button !== Qt.MiddleButton || root.sticky)
                return
            if (!root.dragged && Date.now() - root.pressedAt < 350)
                root.sticky = true // a click: keep scrolling until the next click
            else
                root.stop()
        }
        onCanceled: root.stop()
    }
    // Sticky mode only: covers the window, follows the pointer with no button held, and the
    // next click of any button ends autoscroll and is consumed (it doesn't reach the page).
    MouseArea {
        id: stickyCatcher
        anchors.fill: parent
        enabled: root.sticky
        visible: enabled
        acceptedButtons: Qt.AllButtons
        hoverEnabled: true
        onPositionChanged: (mouse) => root.pointer = Qt.point(mouse.x, mouse.y)
        onPressed: (mouse) => {
            root.stop()
            mouse.accepted = true
        }
    }

    // ~60 updates a second while active; the speed grows faster than the distance so small
    // offsets read finely and big ones travel quickly.
    Timer {
        interval: 16
        repeat: true
        running: root.active
        onTriggered: {
            const t = root.target
            if (!t || !t.visible) { root.stop(); return }
            const offset = root.pointer.y - root.anchorPoint.y
            const distance = Math.abs(offset) - root.deadZone
            if (distance <= 0)
                return
            const step = Math.min(90, Math.pow(distance, 1.35) * 0.045) * (offset < 0 ? -1 : 1)
            const top = t.originY - (t.topMargin || 0)
            const bottom = t.originY + t.contentHeight - t.height + (t.bottomMargin || 0)
            t.contentY = Math.max(top, Math.min(bottom, t.contentY + step))
        }
    }

    // The anchor marker: a small dark-acrylic disc with up/down chevrons.
    Surface {
        visible: root.active
        x: root.anchorPoint.x - width / 2
        y: root.anchorPoint.y - height / 2
        width: 30
        height: 30
        radius: 15
        color: Theme.tooltip
        elevated: true
        Accessible.ignored: true
        Column {
            anchors.centerIn: parent
            spacing: -6
            Icon { name: "chevron-up"; size: 14; color: root.pointer.y < root.anchorPoint.y - root.deadZone ? Theme.textPrimary : Theme.textSecondary }
            Icon { name: "chevron-down"; size: 14; color: root.pointer.y > root.anchorPoint.y + root.deadZone ? Theme.textPrimary : Theme.textSecondary }
        }
    }
    // Tracks the pointer in sticky mode (no button held, so the MouseArea sees no drags; a
    // passive hover handler gets every move) and shows the scroll cursor while active.
    HoverHandler {
        enabled: root.active
        cursorShape: Qt.SizeVerCursor
        onPointChanged: if (root.active && root.sticky) root.pointer = point.position
    }
    Shortcut {
        sequence: "Esc"
        enabled: root.active
        onActivated: root.stop()
    }
}
