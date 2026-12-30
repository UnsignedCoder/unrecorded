pragma Singleton
import QtQuick

// The open sheets and full-screen layers, newest last (14.5.3). Back closes the top one before
// it touches a page's back stack; the predictive back gesture previews on the top one.
QtObject {
    id: overlays
    property var stack: []
    readonly property int count: stack.length
    readonly property var top: stack.length > 0 ? stack[stack.length - 1] : null

    /** Drops entries whose item was destroyed while open (a page or test torn down). */
    function prune() {
        const alive = stack.filter(item => item !== null && item !== undefined)
        if (alive.length !== stack.length)
            stack = alive
    }
    function push(item) {
        if (!item || stack.indexOf(item) >= 0)
            return
        stack = stack.concat([item])
    }
    function remove(item) {
        const i = stack.indexOf(item)
        if (i < 0)
            return
        const next = stack.slice()
        next.splice(i, 1)
        stack = next
    }
    /** Back: dismisses the top overlay. False if nothing was open. */
    function closeTop() {
        prune()
        if (!top)
            return false
        top.dismiss()
        return true
    }
    /** Account switch, sign-out: everything closes. */
    function closeAll() {
        prune()
        for (const item of stack.slice().reverse())
            item.dismiss()
    }
}
