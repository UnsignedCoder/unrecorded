import QtQuick
import QtTest
import YtmDesktop

// The motion system (ADR-0150): every duration is a Theme token scaled by the user's speed
// setting, and 0 everywhere when animation is off. Components only read the tokens, so a
// component built while animation is off doesn't animate at all.
TestCase {
    id: tc
    name: "Motion"
    width: 600
    height: 400
    visible: true
    when: windowShown

    readonly property var keys: ["fast", "normal", "slow", "page", "panel", "list", "shimmer", "spinner", "ambient", "splash"]

    function cleanup() {
        AppSettings.setValue("ui.motion.enabled", true)
        AppSettings.setValue("ui.motion.speed", "normal")
    }

    function test_speedScalesEveryToken() {
        compare(AppSettings.setValue("ui.motion.speed", "normal"), "")
        const normal = {}
        for (const k of keys) {
            verify(Theme.motion[k] > 0, k)
            normal[k] = Theme.motion[k]
        }
        compare(AppSettings.setValue("ui.motion.speed", "fast"), "")
        for (const k of keys)
            compare(Theme.motion[k], Math.round(normal[k] * 0.6), k)
        compare(AppSettings.setValue("ui.motion.speed", "relaxed"), "")
        for (const k of keys)
            compare(Theme.motion[k], Math.round(normal[k] * 1.5), k)
        compare(Theme.motionScale, 1.5)
        // Nothing the user waits on is slow, even on Relaxed.
        verify(Theme.motion.panel <= 400 && Theme.motion.page <= 400, "relaxed stays brisk")
    }

    function test_offMakesEveryDurationZero() {
        compare(AppSettings.setValue("ui.motion.enabled", false), "")
        verify(!Theme.animationsEnabled)
        for (const k of keys)
            compare(Theme.motion[k], 0, k)
        compare(AppSettings.setValue("ui.motion.enabled", true), "")
        verify(Theme.animationsEnabled)
        verify(Theme.motion.normal > 0)
    }

    Component { id: skeletonComp; Skeleton { width: 200; height: 20 } }
    Component { id: spinnerComp; Spinner {} }

    // Looping animations stop (not just get faster) when animation is off.
    function test_loopsStopWhenOff() {
        const sk = createTemporaryObject(skeletonComp, tc)
        verify(sk.children[0].visible, "shimmer shows with animation on")
        AppSettings.setValue("ui.motion.enabled", false)
        verify(!sk.children[0].visible, "shimmer hidden with animation off")
        AppSettings.setValue("ui.motion.enabled", true)
        verify(sk.children[0].visible)
    }

    // The settings page offers both controls and they write the allowlisted keys.
    Component { id: settingsComp; SettingsPage { width: 900; height: 700 } }
    function findChild(item, name) {
        if (!item) return null
        if (item.objectName === name) return item
        const kids = item.children || []
        for (let i = 0; i < kids.length; ++i) {
            const f = findChild(kids[i], name)
            if (f) return f
        }
        if (item.contentItem && item.contentItem !== item) return findChild(item.contentItem, name)
        return null
    }
    // The pill must sit under the selected speed (the 1.0.1 search-scope bug, ADR-0232).
    function pillCovers(control, index) {
        const h = findChild(control, "segmentHighlight")
        const seg = findChild(control, "segment" + index)
        return !!h && !!seg && h.visible && seg.width > 0 && Math.abs(h.x - (4 + seg.x)) < 0.5 && Math.abs(h.width - seg.width) < 0.5
    }
    function test_settingsPageControls() {
        const page = createTemporaryObject(settingsComp, tc)
        const speed = findChild(page, "motionSpeed")
        verify(speed, "speed control exists")
        compare(speed.currentIndex, 1)
        tryVerify(() => pillCovers(speed, 1), 1000, "pill under Normal on open")
        speed.select(2)
        compare(AppSettings.value("ui.motion.speed"), "relaxed")
        compare(Theme.motionScale, 1.5)
        tryVerify(() => pillCovers(speed, 2), 3000, "pill follows to Relaxed")
        // Reopened with a saved speed: the pill starts under it, not under the first option.
        const again = createTemporaryObject(settingsComp, tc)
        const speed2 = findChild(again, "motionSpeed")
        compare(speed2.currentIndex, 2)
        tryVerify(() => pillCovers(speed2, 2), 1000, "pill under Relaxed on reopen")
        waitForRendering(again)
        verify(pillCovers(speed2, 2), "still under Relaxed after the first frame")
        const toggle = findChild(page, "animationsToggle")
        verify(toggle)
        verify(toggle.checked)
        toggle.toggle()
        toggle.toggled()
        compare(AppSettings.value("ui.motion.enabled"), false)
        verify(!speed.enabled, "speed is disabled while animation is off")
        compare(Theme.motion.page, 0)
    }
}
