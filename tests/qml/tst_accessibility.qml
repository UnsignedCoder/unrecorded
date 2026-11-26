import QtQuick
import QtTest
import YtmDesktop

// Keyboard navigation and accessible names (plan 9.8, ADR-0057): Tab walks the shell (title
// bar, sidebar, page lists) and every stop is a named, accessible item; lists are one Tab stop
// moved with the arrows; focus rings show for the keyboard only; Space stays with buttons.
TestCase {
    id: tc
    name: "Accessibility"
    width: 1300
    height: 800
    visible: true
    when: windowShown

    Router { id: testRouter }
    QtObject {
        id: fakeChrome
        property bool maximized: false
        property bool maximizeHovered: false
        property bool maximizePressed: false
        function minimize() {}
        function toggleMaximize() {}
        function close() {}
    }
    function cards(prefix, n) {
        const out = []
        for (let i = 0; i < n; ++i)
            out.push({ kind: "album", title: prefix + " " + (i + 1), subtitle: "Artist", browseId: "MPRE" + i, thumbnail: "" })
        return out
    }

    // The shell's layout without the engine: title bar, sidebar, then page content.
    Component {
        id: shellComp
        Item {
            width: 1300
            height: 800
            property alias titleBar: bar
            property alias shelf: shelf
            property alias after: afterButton
            TitleBar { id: bar; width: parent.width; router: testRouter; chrome: fakeChrome }
            Sidebar { id: side; anchors.top: bar.bottom; anchors.bottom: parent.bottom; router: testRouter }
            Column {
                anchors.top: bar.bottom
                anchors.left: side.right
                anchors.right: parent.right
                spacing: 8
                ShelfCarousel { id: shelf; width: parent.width; shelf: ({ title: "New releases", cards: tc.cards("Album", 6) }) }
                Button { id: afterButton; text: "After the shelf" }
            }
        }
    }

    /** Every item Tab reaches until it comes back round (at most Limit presses). */
    function tabStops(limit) {
        const seen = []
        for (let i = 0; i < limit; ++i) {
            keyClick(Qt.Key_Tab)
            const item = tc.Window.window.activeFocusItem
            if (seen.length > 0 && item === seen[0])
                break
            seen.push(item)
        }
        return seen
    }

    /** Accessible name of an item, or of the control it sits in (text fields put focus on their input). */
    function nameOf(item) {
        for (let it = item; it; it = it.parent) {
            if (it.Accessible && it.Accessible.name)
                return it.Accessible.name
            if (it.Accessible && it.Accessible.ignored === false && it.Accessible.role !== Accessible.NoRole && it.Accessible.role !== Accessible.Client)
                break
        }
        return ""
    }

    function test_tabReachesOnlyNamedItemsAcrossTheShell() {
        const shell = createTemporaryObject(shellComp, tc)
        waitForRendering(shell)
        shell.titleBar.searchField.forceActiveFocus()
        const stops = tabStops(60)
        verify(stops.length >= 8, "too few Tab stops: " + stops.length)
        const names = []
        for (const item of stops) {
            const n = nameOf(item)
            verify(n !== "", "unnamed Tab stop: " + item)
            names.push(n)
        }
        // Reaches the title bar (back/forward), the sidebar entries and the page.
        verify(names.indexOf("Home") >= 0, names.join(" | "))
        verify(names.indexOf("Library") >= 0, names.join(" | "))
        verify(names.indexOf("Settings") >= 0, names.join(" | "))
        verify(names.some(n => n.startsWith("Album 1")), "the shelf is a Tab stop: " + names.join(" | "))
        verify(names.indexOf("After the shelf") >= 0, names.join(" | "))
        // The six cards of the shelf are ONE Tab stop, not six.
        compare(names.filter(n => n.startsWith("Album ")).length, 1, names.join(" | "))
    }

    function test_arrowsMoveInsideAShelfAndTabLeavesIt() {
        const shell = createTemporaryObject(shellComp, tc)
        waitForRendering(shell)
        shell.shelf.children[1].forceActiveFocus(Qt.TabFocusReason) // the shelf's ListView
        tryVerify(() => nameOf(tc.Window.window.activeFocusItem).startsWith("Album 1"))
        keyClick(Qt.Key_Right)
        keyClick(Qt.Key_Right)
        tryVerify(() => nameOf(tc.Window.window.activeFocusItem).startsWith("Album 3"))
        keyClick(Qt.Key_End)
        tryVerify(() => nameOf(tc.Window.window.activeFocusItem).startsWith("Album 6"))
        keyClick(Qt.Key_Tab)
        compare(nameOf(tc.Window.window.activeFocusItem), "After the shelf")
    }

    Component { id: buttonComp; Button { text: "Ring" } }
    Component { id: iconButtonComp; IconButton { iconName: "play"; toolTip: "Play" } }

    function test_focusRingShowsForKeyboardOnly() {
        const b = createTemporaryObject(buttonComp, tc, { x: 20, y: 20 })
        A11y.setKeyboardNavigation(false)
        mouseClick(b)
        verify(b.activeFocus)
        verify(!A11y.keyboardNavigation, "a mouse press clears keyboard mode")
        keyClick(Qt.Key_Tab)
        keyClick(Qt.Key_Backtab)
        verify(A11y.keyboardNavigation, "Tab sets keyboard mode")
        mousePress(b); mouseRelease(b)
        verify(!A11y.keyboardNavigation)
    }

    function test_enterActivatesButtonsLikeSpace() {
        const b = createTemporaryObject(iconButtonComp, tc)
        const spy = createTemporaryObject(spyComp, tc, { target: b, signalName: "clicked" })
        b.forceActiveFocus(Qt.TabFocusReason)
        keyClick(Qt.Key_Return)
        keyClick(Qt.Key_Enter)
        keyClick(Qt.Key_Space)
        compare(spy.count, 3)
        compare(b.Accessible.name, "Play")
        compare(b.Accessible.role, Accessible.Button)
    }
    Component { id: spyComp; SignalSpy {} }

    Component { id: fieldComp; SearchField { placeholderText: "Search" } }
    Component { id: plainComp; Item {} }

    function test_spaceStaysWithFocusedControls() {
        verify(A11y.handlesSpace(createTemporaryObject(buttonComp, tc)))
        verify(A11y.handlesSpace(createTemporaryObject(fieldComp, tc)))
        verify(!A11y.handlesSpace(createTemporaryObject(plainComp, tc)))
        verify(!A11y.handlesSpace(null))
    }

    function test_reducedMotionZeroesThemeDurations() {
        // The tokens a contrast theme or "animations off" replace are the ones components read.
        verify(Theme.motion.normal >= 0)
        compare(typeof A11y.reducedMotion, "boolean")
        compare(typeof A11y.highContrast, "boolean")
        if (A11y.reducedMotion)
            compare(Theme.motion.normal, 0)
    }
}
