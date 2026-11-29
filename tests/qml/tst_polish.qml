import QtQuick
import QtTest
import YtmDesktop

// UI polish 2026-11-27: tooltips that size and sit above everything, slider labels that follow
// the drag, info buttons, and middle-button autoscroll.
Item {
    id: root
    width: 600
    height: 400

    IconButton { id: button; x: 280; y: 200; iconName: "play"; toolTip: "Pause (Space)" }
    InfoButton { id: info; x: 40; y: 40; explanation: "How strongly the visualizer reacts to the music."; topic: "Intensity" }
    Slider { id: slider; x: 40; y: 100; width: 200; from: 0; to: 100; stepSize: 5; value: 20 }

    Flickable {
        id: list
        x: 320; y: 20; width: 200; height: 150
        contentHeight: 2000
        clip: true
        Rectangle { width: 200; height: 2000; color: "#333" }
    }
    AutoScroll { id: autoScroll; anchors.fill: parent; z: 9 }

    function tooltipOf(item) {
        for (let i = 0; i < item.data.length; ++i) {
            const o = item.data[i]
            if (o && o.delay !== undefined && o.timeout !== undefined)
                return o
        }
        return null
    }

    TestCase {
        name: "Polish"
        when: windowShown

        // Every test starts with the pointer parked on empty space and autoscroll idle.
        function init() {
            autoScroll.stop()
            mouseMove(root, root.width - 5, root.height - 5)
            wait(50)
        }

        // ADR-0232: a solid surface is opaque over any base, dark or light, and keeps its tint.
        function test_solidSurfaceIsOpaqueInDarkAndLightThemes() {
            const cases = [
                { base: Theme.background, tint: Theme.tooltip },
                { base: "#ffffff", tint: "#ebf4f4f5" },     // a light theme's tint over its background
                { base: "#80fafafa", tint: "#33000000" },   // even a translucent theme background
            ]
            for (const c of cases) {
                const solid = createTemporaryObject(surfaceComp, root, { solid: true, base: c.base, tint: c.tint })
                compare(solid.color.a, 1, "solid over " + c.base)
                const t = Qt.color(c.tint), b = Qt.color(c.base)
                const wantR = t.r * t.a + b.r * (1 - t.a)
                verify(Math.abs(solid.color.r - wantR) < 0.02, "the tint shows: " + solid.color + " vs " + wantR)
                const glass = createTemporaryObject(surfaceComp, root, { tint: c.tint })
                compare(glass.color.a, Qt.color(c.tint).a, "not solid: the tint as it is")
            }
        }
        Component { id: surfaceComp; Surface { width: 100; height: 50 } }

        function test_tooltipHasASizeABackgroundAndSitsAbove() {
            const tip = root.tooltipOf(button)
            verify(tip)
            compare(tip.delay, Theme.tooltipDelay)
            mouseMove(button, button.width / 2, button.height / 2)
            tryVerify(() => tip.opened, Theme.tooltipDelay + 2000)
            verify(tip.width > 40 && tip.height > 16, "the bubble is sized (it was 0 x 0)")
            compare(tip.background.width, tip.width)
            compare(String(tip.background.color), String(Theme.tooltip))
            verify(tip.y < 0, "above its button")
        }

        function test_tooltipDelayFollowsTheSetting() {
            // Through the real settings path (validation, save, live apply).
            const before = Theme.tooltipDelay
            compare(AppSettings.setValue("ui.tooltip_delay_ms", 1200), "")
            compare(Theme.tooltipDelay, 1200)
            compare(root.tooltipOf(button).delay, 1200)
            verify(AppSettings.setValue("ui.tooltip_delay_ms", 99999) !== "", "out of range is refused")
            compare(AppSettings.setValue("ui.tooltip_delay_ms", before), "")
        }

        function test_infoButtonShowsOnClickWithoutTheDelay() {
            const tip = root.tooltipOf(info)
            verify(tip)
            compare(info.Accessible.name, "About Intensity")
            mouseMove(info, info.width / 2, info.height / 2)
            mouseClick(info)
            verify(info.pinned)
            compare(tip.delay, 0)
            tryVerify(() => tip.opened, 1000)
            mouseMove(root, 5, 5)
            tryVerify(() => !info.pinned, 1000)
        }

        function test_sliderLabelFollowsTheDragBeforeRelease() {
            compare(slider.liveValue, 20)
            mousePress(slider, slider.width * 0.2, slider.height / 2)
            mouseMove(slider, slider.width * 0.81, slider.height / 2)
            compare(slider.value, 20, "value itself still waits for the release (live: false)")
            const live = slider.liveValue
            verify(live >= 75 && live <= 90 && live % 5 === 0, "snapped to a 5-step near the pointer, got " + live)
            mouseRelease(slider, slider.width * 0.81, slider.height / 2)
            compare(slider.value, live, "the release commits what the label showed")
        }

        function test_middleDragScrollsTheListUnderThePointer() {
            list.contentY = 0
            const x = list.x + 100, y = list.y + 60
            mousePress(root, x, y, Qt.MiddleButton)
            verify(autoScroll.active)
            compare(autoScroll.target, list)
            mouseMove(root, x, y + 120, -1, Qt.MiddleButton)
            tryVerify(() => list.contentY > 100, 2000)
            mouseRelease(root, x, y + 120, Qt.MiddleButton)
            verify(!autoScroll.active, "drag-release stops")
        }

        function test_middleClickIsStickyUntilTheNextClick() {
            list.contentY = 600
            const x = list.x + 100, y = list.y + 140 // room above for the upward move, inside the window
            mouseClick(root, x, y, Qt.MiddleButton)
            verify(autoScroll.active && autoScroll.sticky)
            // A real pointer sends a stream of moves; the first hover event after the click only enters.
            for (let step = 1; step <= 4; ++step)
                mouseMove(root, x, y - 30 * step)
            tryVerify(() => list.contentY < 500, 2000)
            mouseClick(root, x, y - 120, Qt.LeftButton)
            verify(!autoScroll.active)
        }

        function test_middleClickOverNothingScrollableIsIgnored() {
            mousePress(root, 20, 380, Qt.MiddleButton)
            verify(!autoScroll.active)
            mouseRelease(root, 20, 380, Qt.MiddleButton)
        }
    }
}
