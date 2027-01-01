pragma ComponentBehavior: Bound
import QtQuick
import YtmDesktop

// The phone app's content (ADR-0326): created by MMain once the engine is attached, so every
// bridge it reads exists. The first run (ADR-0329) comes before the shell, once; then the shell
// on real data (no demo content) and the real player.
FocusScope {
    id: app
    /** The first run was finished or skipped (Settings key `mobile.first_run_done`). */
    property bool firstRunDone: AppSettings.value("mobile.first_run_done") === true
    /** What is on screen is complete: MMain lets the startup animation fade then. */
    readonly property bool contentReady: firstRunDone ? shellLoader.status === Loader.Ready : firstRun.status === Loader.Ready
    readonly property alias shell: shellLoader

    Loader {
        id: firstRun
        objectName: "firstRun"
        anchors.fill: parent
        active: !app.firstRunDone
        focus: active
        sourceComponent: MFirstRun {
            onFinished: app.firstRunDone = true
        }
    }
    Loader {
        id: shellLoader
        objectName: "phoneShell"
        anchors.fill: parent
        active: app.firstRunDone
        focus: active
        sourceComponent: MShell {
            demo: null
            accountName: EngineBridge.accountName
        }
    }
}
