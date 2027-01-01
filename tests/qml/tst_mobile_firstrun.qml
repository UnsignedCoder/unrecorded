import QtQuick
import QtTest
import YtmDesktop

// The phone's first run (14.5.7, ADR-0329) and the app root that puts it before the shell
// (MApp, ADR-0326): the three steps, Back, Skip, sign-in success and failure, the data choices
// writing the same Settings keys as Settings > Data, the battery and notification tips following
// MobilePlatform with their system pages, and 200 % font. No engine: sign-in results are emitted
// by the test.
TestCase {
    id: tc
    name: "MobileFirstRun"
    width: 412
    height: 915
    visible: true
    when: windowShown

    Component {
        id: firstRunComp
        MFirstRun { width: tc.width; height: tc.height }
    }
    Component {
        id: appComp
        MApp { width: tc.width; height: tc.height }
    }
    Component { id: spyComp; SignalSpy {} }
    function spyOn(target, signalName) { return createTemporaryObject(spyComp, tc, { target: target, signalName: signalName }) }

    function init() {
        MobilePlatform.simulate({ reset: true })
        AppSettings.setValue("ui.motion.enabled", false)
        AppSettings.setValue("mobile.first_run_done", false)
    }
    function cleanup() {
        MobilePlatform.simulate({ reset: true })
        MOverlays.closeAll()
        AppSettings.setValue("mobile.first_run_done", false)
        AppSettings.setValue("downloads.wifi_only", true)
        AppSettings.setValue("network.mobile_quality", "normal")
        AppSettings.setValue("network.mobile_prefetch", false)
        AppSettings.setValue("ui.motion.enabled", true)
    }
    function make() {
        const flow = createTemporaryObject(firstRunComp, tc)
        verify(flow)
        wait(30)
        return flow
    }
    function tap(item) {
        verify(item, "item to tap")
        verify(item.visible, item.objectName + " is visible")
        mouseClick(item)
    }

    function test_threeStepsInOrder() {
        const flow = make()
        compare(flow.step, 0)
        verify(findChild(flow, "firstRunSignIn").visible)
        compare(findChild(flow, "firstRunPrimary").text, qsTr("Sign in"))
        tap(findChild(flow, "firstRunSecondary")) // Not now
        compare(flow.step, 1)
        verify(findChild(flow, "firstRunData").visible)
        verify(!findChild(flow, "firstRunSignIn").visible)
        verify(!findChild(flow, "firstRunSecondary").visible)
        compare(findChild(flow, "firstRunPrimary").text, qsTr("Continue"))
        tap(findChild(flow, "firstRunPrimary"))
        compare(flow.step, 2)
        verify(findChild(flow, "firstRunTips").visible)
        compare(findChild(flow, "firstRunPrimary").text, qsTr("Start listening"))
        const finished = spyOn(flow, "finished")
        tap(findChild(flow, "firstRunPrimary"))
        compare(finished.count, 1)
        compare(AppSettings.value("mobile.first_run_done"), true)
        compare(MobilePlatform.lastHaptic, "confirm")
    }

    function test_backGoesOneStepThenLeaves() {
        const flow = make()
        flow.next()
        flow.next()
        compare(flow.step, 2)
        keyClick(Qt.Key_Escape) // the Back shortcut (the system Back key on Android)
        compare(flow.step, 1)
        compare(flow.back(), "step")
        compare(flow.step, 0)
        const left = spyOn(MobilePlatform, "taskMovedToBack")
        compare(flow.back(), "leave")
        compare(left.count, 1)
        compare(flow.step, 0)
        compare(AppSettings.value("mobile.first_run_done"), false) // leaving isn't finishing
    }

    function test_skipFinishesFromAnyStep() {
        const flow = make()
        flow.next()
        const finished = spyOn(flow, "finished")
        tap(findChild(flow, "firstRunSkip"))
        compare(finished.count, 1)
        compare(AppSettings.value("mobile.first_run_done"), true)
    }

    function test_signInSuccessMovesOnAndFailureExplains() {
        const flow = make()
        tap(findChild(flow, "firstRunPrimary")) // Sign in
        verify(flow.signingIn)
        verify(!findChild(flow, "firstRunPrimary").enabled)
        EngineBridge.signInFinished(false, "The sign-in window was closed")
        verify(!flow.signingIn)
        compare(flow.step, 0)
        const problem = findChild(flow, "firstRunSignInProblem")
        verify(problem.visible)
        compare(problem.text, "The sign-in window was closed")
        tap(findChild(flow, "firstRunPrimary")) // try again
        verify(!problem.visible)
        EngineBridge.signInFinished(true, "Alex")
        compare(flow.step, 1)
        // A late result on another step doesn't move the flow.
        EngineBridge.signInFinished(true, "Alex")
        compare(flow.step, 1)
    }

    function test_dataChoicesWriteTheSettings() {
        const flow = make()
        flow.next()
        const quality = findChild(flow, "firstRunQuality")
        compare(quality.currentIndex, 1) // "normal", the default
        quality.activated(0)
        compare(AppSettings.value("network.mobile_quality"), "low")
        tryCompare(quality, "currentIndex", 0)
        const wifiOnly = findChild(flow, "firstRunWifiOnly")
        verify(wifiOnly.checked)
        tap(wifiOnly)
        compare(AppSettings.value("downloads.wifi_only"), false)
        const prefetch = findChild(flow, "firstRunPrefetch")
        verify(!prefetch.checked)
        tap(prefetch)
        compare(AppSettings.value("network.mobile_prefetch"), true)
    }

    function test_tipsFollowTheSystem() {
        const flow = make()
        flow.step = 2
        wait(30)
        const battery = findChild(flow, "firstRunBattery")
        const notifications = findChild(flow, "firstRunNotifications")
        // Defaults: not restricted, notifications on: nothing to fix.
        verify(!findChild(battery, "firstRunBatteryAction").visible)
        verify(!findChild(notifications, "firstRunNotificationsAction").visible)
        MobilePlatform.simulate({ batteryOptimized: true, notificationsAllowed: false })
        wait(30)
        verify(findChild(battery, "firstRunBatteryAction").visible)
        verify(findChild(notifications, "firstRunNotificationsAction").visible)
        // The desktop has no system pages: the calls answer false, and nothing breaks.
        tap(findChild(battery, "firstRunBatteryAction"))
        tap(findChild(notifications, "firstRunNotificationsAction"))
        // The user changed them in the system pages: Android reports it on resume.
        MobilePlatform.simulate({ batteryOptimized: false, notificationsAllowed: true })
        wait(30)
        verify(!findChild(battery, "firstRunBatteryAction").visible)
        verify(!findChild(notifications, "firstRunNotificationsAction").visible)
    }

    function test_insetsAndLargeFont() {
        MobilePlatform.simulate({ insetTop: 48, insetBottom: 32, fontScale: 2.0 })
        const flow = make()
        const skip = findChild(flow, "firstRunSkip")
        const primary = findChild(flow, "firstRunPrimary")
        verify(skip.mapToItem(flow, 0, 0).y >= 48)
        verify(primary.mapToItem(flow, 0, primary.height).y <= flow.height - 32 + 0.5)
        verify(primary.height >= 48)
        flow.next()
        wait(30)
        // Every switch row fits the width at 200 %.
        const wifiOnly = findChild(flow, "firstRunWifiOnly")
        verify(wifiOnly.width <= flow.width)
        verify(wifiOnly.height >= MTokens.rowOneLine)
    }

    function test_appShowsFirstRunOnceThenTheShell() {
        const app = createTemporaryObject(appComp, tc)
        verify(app)
        verify(!app.firstRunDone)
        const firstRun = findChild(app, "firstRun")
        tryCompare(firstRun, "status", Loader.Ready)
        verify(app.contentReady)
        verify(findChild(app, "phoneShell").item === null)
        firstRun.item.finish()
        verify(app.firstRunDone)
        tryCompare(findChild(app, "phoneShell"), "status", Loader.Ready)
        verify(!firstRun.active)
        verify(app.contentReady)
        compare(app.shell.item.demo, null) // real pages, no made-up content
        // A second start reads the flag: straight to the shell.
        const again = createTemporaryObject(appComp, tc)
        verify(again.firstRunDone)
        tryCompare(findChild(again, "phoneShell"), "status", Loader.Ready)
        verify(!findChild(again, "firstRun").active)
    }
}
