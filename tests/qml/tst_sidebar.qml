import QtQuick
import QtTest
import YtmDesktop

// The compact sidebar (ADR-0152): icon-only by default, a toggle (and Ctrl+B) to expand,
// the width animates with Theme.motion.panel, the choice persists through AppSettings, and
// keyboard navigation and accessible names work in both modes.
TestCase {
    id: tc
    name: "Sidebar"
    width: 900
    height: 700
    visible: true
    when: windowShown

    Router { id: testRouter }

    Component {
        id: shellComp
        Item {
            width: 900
            height: 700
            property alias side: side
            property alias page: pageButton
            Sidebar { id: side; anchors.top: parent.top; anchors.bottom: parent.bottom; width: implicitWidth; router: testRouter }
            Rectangle {
                id: content
                anchors.left: side.right
                anchors.right: parent.right
                height: parent.height
                color: "transparent"
                Button { id: pageButton; text: "Page button" }
            }
        }
    }

    function init() {
        AppSettings.setValue("ui.motion.enabled", true)
        AppSettings.setValue("ui.motion.speed", "normal")
        AppSettings.setValue("ui.sidebar.compact", true)
        A11y.setKeyboardNavigation(false)
    }
    function cleanupTestCase() {
        AppSettings.setValue("ui.sidebar.compact", true)
    }

    function findByName(item, name) {
        if (!item) return null
        if (item.objectName === name) return item
        const kids = item.children || []
        for (let i = 0; i < kids.length; ++i) {
            const f = findByName(kids[i], name)
            if (f) return f
        }
        if (item.contentItem && item.contentItem !== item) return findByName(item.contentItem, name)
        return null
    }
    function navItems(item, out) {
        out = out || []
        if (!item) return out
        if (item.hasOwnProperty("compact") && item.hasOwnProperty("rovingFocus"))
            out.push(item)
        const kids = item.children || []
        for (let i = 0; i < kids.length; ++i)
            navItems(kids[i], out)
        return out
    }

    /** The ToolTip popup an item declares (popups live in `data`, not `children`). */
    function tooltipOf(item) {
        for (let i = 0; i < item.data.length; ++i)
            if (item.data[i] && item.data[i].hasOwnProperty("delay") && item.data[i].hasOwnProperty("timeout")) return item.data[i]
        return null
    }

    function test_compactIsTheDefaultAndToggles() {
        const shell = createTemporaryObject(shellComp, tc)
        const side = shell.side
        verify(side.compact)
        compare(side.implicitWidth, side.compactWidth)
        const toggle = findByName(side, "sidebarToggle")
        verify(toggle)
        compare(toggle.Accessible.name, "Expand sidebar (Ctrl+B)")
        mouseClick(toggle)
        compare(AppSettings.value("ui.sidebar.compact"), false, "the choice is saved")
        verify(!side.compact)
        // The width animates: mid-way it is between the two widths, then it settles.
        verify(side.implicitWidth < side.fullWidth, "animating, not jumping")
        tryCompare(side, "implicitWidth", side.fullWidth, 2000)
        // The labels are visible in the full sidebar, hidden (faded) in the compact one.
        const items = navItems(side)
        verify(items.length >= 6, "home, explore, library, history, settings, appearance")
        for (const it of items)
            verify(!it.compact)
        // Ctrl+B goes back.
        keyClick(Qt.Key_B, Qt.ControlModifier)
        verify(side.compact)
        tryCompare(side, "implicitWidth", side.compactWidth, 2000)
        compare(AppSettings.value("ui.sidebar.compact"), true)
    }

    function test_persistedChoiceIsRestored() {
        AppSettings.setValue("ui.sidebar.compact", false)
        const shell = createTemporaryObject(shellComp, tc)
        verify(!shell.side.compact)
        compare(shell.side.implicitWidth, shell.side.fullWidth, "starts at its saved width without animating")
    }

    function test_animationOffJumps() {
        AppSettings.setValue("ui.motion.enabled", false)
        const shell = createTemporaryObject(shellComp, tc)
        shell.side.toggleCompact()
        compare(shell.side.implicitWidth, shell.side.fullWidth, "no animation when motion is off")
        AppSettings.setValue("ui.motion.enabled", true)
    }

    // Keyboard: Tab reaches the toggle and the entries, Up/Down step between them, every stop
    // is named after its label in both modes, and compact mode shows the label as a tooltip.
    function checkKeyboard(compactMode) {
        AppSettings.setValue("ui.sidebar.compact", compactMode)
        const shell = createTemporaryObject(shellComp, tc)
        const side = shell.side
        tryCompare(side, "implicitWidth", compactMode ? side.compactWidth : side.fullWidth, 2000)
        const toggle = findByName(side, "sidebarToggle")
        toggle.forceActiveFocus(Qt.TabFocusReason)
        A11y.setKeyboardNavigation(true)
        const names = []
        for (let i = 0; i < 8; ++i) {
            keyClick(Qt.Key_Tab)
            const f = tc.Window.window.activeFocusItem
            names.push(f ? f.Accessible.name : "")
            if (f === shell.page) break
        }
        verify(names.indexOf("Home") >= 0, names.join(" | "))
        verify(names.indexOf("Explore") >= 0, names.join(" | "))
        // Arrows step through the entries.
        const items = navItems(side)
        const home = items.find(it => it.text === "Home")
        home.forceActiveFocus(Qt.TabFocusReason)
        keyClick(Qt.Key_Down)
        compare(tc.Window.window.activeFocusItem.Accessible.name, "Explore")
        keyClick(Qt.Key_Up)
        compare(tc.Window.window.activeFocusItem.Accessible.name, "Home")
        compare(home.Accessible.name, "Home")
        // Enter activates in both modes.
        keyClick(Qt.Key_Down)
        keyClick(Qt.Key_Return)
        compare(testRouter.current.page, "explore")
        testRouter.reset("home", {})
        // The label as a tooltip in compact mode (immediately for keyboard focus), never in full mode.
        const explore = items.find(it => it.text === "Explore")
        const tip = tooltipOf(explore)
        verify(tip, "tooltip exists")
        tryCompare(tip, "visible", compactMode, 1000)
    }
    function test_keyboardInCompactMode() { checkKeyboard(true) }
    function test_keyboardInFullMode() { checkKeyboard(false) }

    function test_hoverShowsTheLabelInCompactMode() {
        const shell = createTemporaryObject(shellComp, tc)
        const items = navItems(shell.side)
        const library = items.find(it => it.text === "Library")
        verify(library.compact)
        mouseMove(library, library.width / 2, library.height / 2)
        tryVerify(() => library.hovered, 1000)
        const tip = tooltipOf(library)
        verify(tip, "tooltip exists")
        compare(tip.text, "Library")
        tryCompare(tip, "visible", true, 2000)
        mouseMove(shell.page, 5, 5)
    }
}
