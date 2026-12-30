import QtQuick
import YtmDesktop

// One tab's pages (14.5.2): mirrors its Router's back stack with live page items, so Back
// returns to a page exactly as it was left (scroll position, filters). Push slides the new page
// in from the trailing side with a fade (M3 shared axis X); pop reverses it. The pages under the
// top one are hidden, not destroyed. Predictive back (`backProgress`) previews the page beneath.
Item {
    id: stack
    /** The tab's Router. */
    property Router router: null
    /** Page name → Component; the shell fills it. Unknown names use `fallback`. */
    property var components: ({})
    property Component fallback: null
    /** Called with each new page (the shell sets its props and wires its signals). */
    property var setup: null
    /** The top app bar's height (with the status bar) over the stack (ADR-0307). */
    property real topClearance: 0
    property var items: []
    readonly property MPage topPage: items.length > 0 ? items[items.length - 1] : null
    readonly property MPage belowPage: items.length > 1 ? items[items.length - 2] : null
    readonly property int depth: items.length
    /** Predictive back on this stack (0 to 1); `fromLeft`: the gesture came from the left edge. */
    property real backProgress: 0
    property bool backFromLeft: true
    /** A transition is running, or a route change waits for its sync (see Connections). */
    readonly property bool animating: running > 0 || pending
    property int running: 0
    property bool pending: false

    clip: true

    function componentFor(page) { return components[page] || fallback }
    function create(route) {
        const comp = componentFor(route.page)
        if (!comp)
            return null
        const page = comp.createObject(stack, { route: route, width: stack.width, height: stack.height })
        if (!page) {
            console.warn("MPageStack: cannot create", route.page, comp.errorString())
            return null
        }
        page.width = Qt.binding(() => stack.width)
        // The stack runs under the top app bar: pages start below it, immersive ones at the top.
        page.y = Qt.binding(() => page.immersive ? 0 : stack.topClearance)
        page.height = Qt.binding(() => stack.height - page.y)
        page.topClearance = Qt.binding(() => stack.topClearance)
        if (setup)
            setup(page)
        page.ready = true
        return page
    }
    function clear() {
        for (const item of items)
            item.destroy()
        items = []
    }
    /** Brings the items in line with the router (called on every route change). */
    function sync() {
        if (!router)
            return
        pending = false
        const depthWanted = router.backStack.length + 1
        if (items.length === 0 || router.direction === 0) {
            clear()
            const first = create(router.current)
            if (first)
                items = [first]
            return
        }
        if (router.direction > 0) {
            const page = create(router.current)
            if (!page)
                return
            const prev = topPage
            items = items.concat([page])
            // The Router keeps 50 pages of history: drop the oldest page item past that.
            while (items.length > depthWanted) {
                items[0].destroy()
                items = items.slice(1)
            }
            enter(page, prev)
            return
        }
        // Back: pop down to the router's depth.
        while (items.length > Math.max(1, depthWanted)) {
            const gone = topPage
            items = items.slice(0, -1)
            leave(gone, topPage)
        }
        // A go and a back in one turn can leave a different page on top: replace it.
        if (topPage && !router.sameDestination(topPage.route, router.current)) {
            const page = create(router.current)
            if (page) {
                const old = topPage
                items = items.slice(0, -1).concat([page])
                old.destroy()
            }
        }
    }
    function enter(page, prev) {
        page.x = stack.width * 0.15
        page.opacity = 0
        page.visible = true
        animate(page, 0, 1, 1, null)
        if (prev)
            animate(prev, -stack.width * 0.1, 0, 1, () => { if (prev !== stack.topPage) prev.visible = false; prev.x = 0; prev.opacity = 1 })
        page.forceActiveFocus(Qt.OtherFocusReason)
    }
    function leave(gone, revealed) {
        if (revealed) {
            revealed.visible = true
            if (backProgress === 0) {
                revealed.x = -stack.width * 0.1
                revealed.opacity = 0
            }
            animate(revealed, 0, 1, 1, null)
            revealed.forceActiveFocus(Qt.OtherFocusReason)
        }
        gone.z = 1
        animate(gone, stack.width * 0.15, 0, gone.scale, () => gone.destroy())
        backProgress = 0
    }
    function animate(item, toX, toOpacity, toScale, done) {
        running += 1
        const a = slide.createObject(stack, { subject: item, toX: toX, toOpacity: toOpacity, toScale: toScale })
        a.finished.connect(() => {
            running -= 1
            if (done)
                done()
            a.destroy()
        })
        a.start()
    }
    Component {
        id: slide
        ParallelAnimation {
            property Item subject
            property real toX
            property real toOpacity
            property real toScale
            NumberAnimation { target: subject; property: "x"; to: toX; duration: Theme.motion.page; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.emphasizedDecelerate }
            NumberAnimation { target: subject; property: "opacity"; to: toOpacity; duration: Theme.motion.page; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.standard }
            NumberAnimation { target: subject; property: "scale"; to: toScale; duration: Theme.motion.page; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.standard }
        }
    }

    // Predictive back: the top page shrinks to 90 % and drifts away from the gesture's edge;
    // the page beneath shows through. Past the commit point the Back key arrives and sync() pops.
    onBackProgressChanged: {
        const p = backProgress
        if (!topPage || !belowPage || p <= 0)
            return
        belowPage.visible = true
        belowPage.opacity = Math.min(1, p * 2)
        belowPage.x = 0
        topPage.scale = 1 - 0.1 * p
        topPage.x = (backFromLeft ? 1 : -1) * stack.width * 0.05 * p
    }
    /** The gesture was cancelled: the top page settles back. */
    function cancelBack() {
        if (!topPage)
            return
        const t = topPage, b = belowPage
        backProgress = 0
        animate(t, 0, 1, 1, () => { if (b && b !== stack.topPage) { b.visible = false; b.opacity = 1 } })
    }

    Connections {
        target: stack.router
        // Later, not now: Router.back() sets `current` before it trims `backStack`, and
        // popToRoot() calls back() several times in one turn (one sync for all of them).
        function onCurrentChanged() { stack.pending = true; Qt.callLater(stack.sync) }
    }
    Component.onCompleted: sync()
}
