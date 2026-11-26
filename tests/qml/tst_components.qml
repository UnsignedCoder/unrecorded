import QtQuick
import QtTest
import YtmDesktop

// Design-system components (6.4/6.8): behaviour, keyboard and accessibility, no network.
TestCase {
    id: tc
    name: "Components"
    width: 800
    height: 600
    visible: true
    when: windowShown

    Component { id: buttonComp; Button { text: "Play"; iconName: "play" } }
    Component { id: iconButtonComp; IconButton { iconName: "more"; toolTip: "More" } }
    Component { id: sliderComp; Slider { width: 300; from: 0; to: 100; value: 25; bufferedRanges: [[0, 60]] } }
    Component { id: chipComp; Chip { text: "Relax" } }
    Component { id: rowComp; TrackRow { width: 600; track: ({ videoId: "x", title: "Song", artistsText: "Ann", playable: false }) } }
    Component { id: searchComp; SearchField { placeholderText: "Search" } }
    Component { id: toastComp; ToastHost { width: 600 } }

    Component { id: spyComp; SignalSpy {} }
    function spyOn(target, signalName) { return createTemporaryObject(spyComp, tc, { target: target, signalName: signalName }) }

    function test_buttonClicksByMouseAndKeyboard() {
        const b = createTemporaryObject(buttonComp, tc)
        const spy = spyOn(b, "clicked")
        mouseClick(b)
        compare(spy.count, 1)
        b.forceActiveFocus(Qt.TabFocusReason)
        keyClick(Qt.Key_Space)
        compare(spy.count, 2)
        compare(b.Accessible.name, "Play")
        verify(b.activeFocus) // Space activated it via keyboard focus (visualFocus needs an active window, not guaranteed unattended)
    }

    function test_iconButtonIsNamedByItsTooltip() {
        const b = createTemporaryObject(iconButtonComp, tc)
        compare(b.Accessible.name, "More")
    }

    function test_sliderSeeksOnReleaseNotWhileDragging() {
        const s = createTemporaryObject(sliderComp, tc)
        verify(!s.live)
        const spy = spyOn(s, "moved")
        mousePress(s, s.width * 0.8, s.height / 2)
        mouseMove(s, s.width * 0.9, s.height / 2)
        mouseRelease(s, s.width * 0.9, s.height / 2)
        verify(s.value > 80)
    }

    function test_chipToggles() {
        const c = createTemporaryObject(chipComp, tc)
        verify(!c.checked)
        mouseClick(c)
        verify(c.checked)
    }

    function test_unplayableTrackRowIsDimmedAndDoesNotPlay() {
        const r = createTemporaryObject(rowComp, tc)
        verify(r.opacity < 0.5)
        const spy = spyOn(r, "play")
        mouseDoubleClickSequence(r)
        compare(spy.count, 0)
        verify(r.Accessible.name.indexOf("unavailable") >= 0)
    }

    function test_searchSubmitsTrimmedTextAndEscapeClears() {
        const f = createTemporaryObject(searchComp, tc)
        const spy = spyOn(f, "submitted")
        f.forceActiveFocus()
        f.text = "  daft punk  "
        keyClick(Qt.Key_Return)
        compare(spy.count, 1)
        compare(spy.signalArguments[0][0], "daft punk")
        f.text = "   "
        keyClick(Qt.Key_Return)
        compare(spy.count, 1) // whitespace isn't a search
        f.text = "x"
        keyClick(Qt.Key_Escape)
        compare(f.text, "")
    }

    function test_toastsQueueAndExpire() {
        const t = createTemporaryObject(toastComp, tc)
        let undone = false
        t.show("Added to queue", "Undo", () => { undone = true })
        t.show("Second")
        compare(t.count, 2)
        verify(!undone)
        // They leave on their own (4 s), action or not. Geometry isn't asserted: positioners only
        // lay out when the window renders, which an unattended test window may not do.
        tryVerify(() => t.count === 0, 6000)
    }

    function test_themeTokensAreAvailable() {
        verify(Theme.spacing.m > 0)
        verify(Theme.font.body >= 10)
        verify(Theme.fontFamily.length > 0)
        compare(String(Theme.name), "Default Dark")
    }
}
