import QtQml
import QtQuick
import QtQuick.Window
import YtmDesktop

// The main window (plan 6.5, ADR-0210). It appears at once with the startup animation over the
// theme's background; the engine starts on a worker meanwhile. Nothing here may read a bridge
// or model that needs the engine (EngineBridge, PlayerBridge, AppSettings, Desktop, ...): those
// all live in AppShell, which is created only once `Startup.engineReady` is true. The animation
// waits for the shell's first page before it fades, so the cached Home is still the first
// content anyone sees.
Window {
    id: root
    width: 1280
    height: 820
    minimumWidth: 900
    minimumHeight: 600
    // Autostart with close-to-tray starts in the tray (9.6). Read by main() before the engine exists.
    visible: !Startup.startHidden
    color: Theme.background
    title: "Unrecorded" // the product name is not translated

    // The custom frame from the first frame (a native title bar must never flash): the title bar
    // registers itself once the shell exists; until then the whole window is client area.
    WindowChrome {
        id: windowChrome
        window: root
        titleBar: shell.item ? shell.item.titleBar : null
        maximizeButton: shell.item ? shell.item.maximizeButton : null
        interactiveItems: shell.item ? shell.item.interactiveItems : []
    }

    // Everything that reads the engine. Loaded by URL, not as an inline component: Main.qml then
    // doesn't import AppShell's type tree (every page, bridge and design type), so the window's
    // first frame doesn't wait for it. The types are loaded on the type loader thread, creation
    // is incubated in slices between the animation's frames (StartupIncubation), and the shell
    // is shown only when complete.
    Loader {
        id: shell
        objectName: "appShell"
        anchors.fill: parent
        asynchronous: true
        visible: status === Loader.Ready
        focus: true
        function start() {
            if (Startup.engineReady && source.toString() === "")
                setSource(Qt.resolvedUrl("shell/AppShell.qml"), { appWindow: root, chrome: windowChrome })
        }
        Component.onCompleted: start()
        // Main.qml failing to load quits (main()); so does the shell, which is most of the app.
        onStatusChanged: if (status === Loader.Error) { console.error("The app shell failed to load"); Qt.exit(1) }
        Connections {
            target: Startup
            function onEngineReadyChanged() { shell.start() }
        }
        // The first page is up: main() logs the time and hands incubation back to the window.
        readonly property bool contentReady: status === Loader.Ready && item.contentReady
        onContentReadyChanged: if (contentReady) Startup.markShellReady()
    }

    // Animated startup (9.11.3): above everything, takes no input. It holds before its fade until
    // the shell's first page is complete (ADR-0210), then fades. Not created at all with Windows
    // "Animation effects" off, or when starting hidden in the tray.
    Loader {
        id: startupSplash
        anchors.fill: parent
        z: 10000
        active: !Startup.reduceMotion && Theme.motion.splash > 0 && !Startup.startHidden
        sourceComponent: StartupSplash { contentReady: shell.contentReady }
        // Freed once finished (later, not inside the item's own signal).
        onLoaded: item.doneChanged.connect(() => Qt.callLater(() => { startupSplash.active = false }))
    }
}
