import QtQml
import QtQuick
import QtQuick.Window
import YtmDesktop

// The phone's window (Android, ADR-0326; the desktop's Main.qml, ADR-0210, in its phone form).
// It shows at once over the system splash, which Android hands over to on its first frame
// (main() calls hideSplashScreen, ADR-0328), with the startup animation; the engine starts on a
// worker meanwhile. Nothing here reads a bridge that needs the engine: those live in MApp, loaded
// by URL once `Startup.engineReady`, so the first frame doesn't wait for its type tree.
Window {
    id: root
    visible: true
    color: Theme.background
    title: "Unrecorded" // the product name is not translated

    Loader {
        id: app
        objectName: "phoneApp"
        anchors.fill: parent
        asynchronous: true
        visible: status === Loader.Ready
        focus: true
        function start() {
            if (Startup.engineReady && source.toString() === "")
                setSource(Qt.resolvedUrl("MApp.qml"))
        }
        Component.onCompleted: start()
        onStatusChanged: if (status === Loader.Error) { console.error("The phone app failed to load"); Qt.exit(1) }
        Connections {
            target: Startup
            function onEngineReadyChanged() { app.start() }
        }
        readonly property bool contentReady: status === Loader.Ready && item.contentReady
        onContentReadyChanged: if (contentReady) Startup.markShellReady()
    }

    // The startup animation (9.11.3) between the system splash and the first page; not created
    // when the system's animator scale is 0 (Theme.motion.splash is then 0).
    Loader {
        id: startupSplash
        anchors.fill: parent
        z: 10000
        active: !Startup.reduceMotion && Theme.motion.splash > 0
        sourceComponent: StartupSplash { contentReady: app.contentReady }
        onLoaded: item.doneChanged.connect(() => Qt.callLater(() => { startupSplash.active = false }))
    }
}
