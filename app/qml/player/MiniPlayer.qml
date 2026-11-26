import QtQuick
import QtQuick.Window
import YtmDesktop

// Mini player (7.13): a frameless, always-on-top compact window with the artwork, title,
// transport and seek. Drag anywhere on it to move it; it reopens where it was left (the
// position persists through PlayerBridge, clamped back on screen if a monitor went away).
// Toggle: the player bar button or Ctrl+Shift+M (also inside this window).
Window {
    id: mini
    /** The main window, raised by "back to the full player". */
    property var mainWindow: null

    width: 380
    height: 112
    minimumWidth: 380
    maximumWidth: 380
    minimumHeight: 112
    maximumHeight: 112
    flags: Qt.Tool | Qt.FramelessWindowHint | Qt.WindowStaysOnTopHint
    color: Theme.surfaceRaised
    title: qsTr("Mini player")

    /** Moves the window to the saved position, or the bottom-right of the primary screen. */
    function place() {
        // The main window's screen (not Screen.desktopAvailable*, which span every monitor).
        const s = mainWindow && mainWindow.screen ? mainWindow.screen : Qt.application.screens[0]
        let x = s.virtualX + s.width - width - 24
        let y = s.virtualY + s.height - height - 72 // clear of a bottom taskbar
        if (PlayerBridge.miniPlayerPositionSaved) {
            const p = PlayerBridge.miniPlayerPosition
            // Only use it if it's still on some screen (monitors can be unplugged).
            for (let i = 0; i < Qt.application.screens.length; ++i) {
                const sc = Qt.application.screens[i]
                if (p.x >= sc.virtualX - width / 2 && p.x < sc.virtualX + sc.width - width / 2 && p.y >= sc.virtualY && p.y < sc.virtualY + sc.height - height / 2) {
                    x = p.x
                    y = p.y
                    break
                }
            }
        }
        mini.x = x
        mini.y = y
    }
    onVisibleChanged: if (visible) place()

    Rectangle {
        anchors.fill: parent
        color: "transparent"
        border.color: Theme.divider
    }

    // Drag to move: the system move keeps Aero Snap and multi-monitor behaviour.
    DragHandler {
        target: null
        onActiveChanged: if (active) mini.startSystemMove()
    }
    // Remember where it was put (window moves arrive as x/y changes).
    Timer {
        id: savePosition
        interval: 300
        onTriggered: PlayerBridge.setMiniPlayerPosition(Qt.point(mini.x, mini.y))
    }
    onXChanged: if (visible) savePosition.restart()
    onYChanged: if (visible) savePosition.restart()

    Shortcut { sequence: "Ctrl+Shift+M"; onActivated: PlayerUi.miniPlayerOpen = false }
    Shortcut { sequence: "Space"; onActivated: PlayerBridge.togglePause() }

    Row {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.right: parent.right
        anchors.margins: Theme.spacing.m
        spacing: Theme.spacing.m

        Artwork {
            width: 64
            height: 64
            url: PlayerBridge.track.thumbnail || ""
            sizePx: 120
            radius: Theme.radius.s
        }
        Column {
            width: parent.width - 64 - parent.spacing
            spacing: 2
            Item {
                width: parent.width
                height: 22
                Label {
                    anchors.left: parent.left
                    anchors.right: buttons.left
                    anchors.verticalCenter: parent.verticalCenter
                    role: "title"
                    text: PlayerBridge.ad ? qsTr("Advertisement") : (PlayerBridge.track.title || qsTr("Nothing playing"))
                }
                Row {
                    id: buttons
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    IconButton {
                        width: 28; height: 28; iconSize: 16
                        iconName: "arrow-back"
                        toolTip: qsTr("Back to the full player")
                        onClicked: {
                            PlayerUi.miniPlayerOpen = false
                            if (mini.mainWindow) { mini.mainWindow.showNormal(); mini.mainWindow.raise(); mini.mainWindow.requestActivate() }
                        }
                    }
                    IconButton {
                        width: 28; height: 28; iconSize: 16
                        iconName: "close"
                        toolTip: qsTr("Close mini player (Ctrl+Shift+M)")
                        onClicked: PlayerUi.miniPlayerOpen = false
                    }
                }
            }
            Label {
                width: parent.width
                role: "caption"
                secondary: true
                text: PlayerBridge.track.artistsText || ""
            }
            TransportControls { compact: true }
        }
    }
    SeekBar {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: Theme.spacing.s
        anchors.rightMargin: Theme.spacing.s
        height: 16
    }
}
