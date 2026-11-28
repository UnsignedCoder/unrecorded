pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import YtmDesktop

// The compact player of full-screen lyrics (UI polish, ADR-0177): a slim floating acrylic bar
// under the lyrics card that replaces the hidden player bar. Small art, title and artist,
// previous / play / next, a thin seek bar along its top edge with the times, volume, the Jam
// button, the background switch and the
// exit-full-screen button. FullScreenLyrics fades it out when the pointer rests; it never
// hides while keyboard focus is inside it.
Item {
    id: root
    /** Emitted by the exit button. */
    signal exitRequested()
    /** The pointer is over the bar (FullScreenLyrics keeps it shown meanwhile). */
    readonly property bool hovered: hover.hovered
    /** The seek or volume slider is being dragged, or the Jam panel is open. */
    readonly property bool interacting: seek.pressed || volume.pressed || jamButton.panel.opened || connectButton.panel.opened
    /** The background switch (tests). */
    readonly property alias backgroundToggle: bgToggle
    /** The Jam button (tests). */
    readonly property alias jamButton: jamButton
    /** The devices button (tests). */
    readonly property alias connectButton: connectButton

    implicitHeight: 64
    Accessible.role: Accessible.Pane
    Accessible.name: qsTr("Player")

    HoverHandler { id: hover }

    Surface {
        anchors.fill: parent
        color: Theme.acrylic
        radius: Theme.radius.l
        elevated: true
    }

    // Thin seek bar on the top edge (the player bar's pattern), the times in the row below.
    SeekBar {
        id: seek
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: Theme.radius.l
        anchors.rightMargin: Theme.radius.l
        anchors.topMargin: -7
        height: 14
        z: 2
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: Theme.spacing.m
        anchors.rightMargin: Theme.spacing.s
        anchors.topMargin: Theme.spacing.xs
        spacing: Theme.spacing.m

        Artwork {
            Layout.preferredWidth: 40
            Layout.preferredHeight: 40
            url: PlayerBridge.track.thumbnail || ""
            sizePx: 120
            radius: Theme.radius.s
            Accessible.ignored: true
        }
        ColumnLayout {
            Layout.fillWidth: true
            Layout.minimumWidth: 80
            spacing: 0
            Label {
                Layout.fillWidth: true
                role: "body"
                font.weight: Font.DemiBold
                text: PlayerBridge.ad ? qsTr("Advertisement") : (PlayerBridge.track.title || qsTr("Nothing playing"))
            }
            Label {
                Layout.fillWidth: true
                role: "caption"
                secondary: true
                visible: !PlayerBridge.ad && text !== ""
                text: PlayerBridge.track.artistsText || ""
            }
        }
        TransportControls {
            compact: true
        }
        Label {
            role: "caption"
            secondary: true
            text: PlayerUi.formatTime(PlayerBridge.position) + " / " + PlayerUi.formatTime(PlayerBridge.duration)
            Accessible.name: qsTr("%1 of %2").arg(PlayerUi.formatTime(PlayerBridge.position)).arg(PlayerUi.formatTime(PlayerBridge.duration))
        }
        IconButton {
            iconName: PlayerBridge.muted || PlayerBridge.volume === 0 ? "volume-mute" : "volume"
            iconSize: 20
            toolTip: PlayerBridge.muted ? qsTr("Unmute") : qsTr("Mute")
            onClicked: PlayerBridge.toggleMute()
        }
        Slider {
            id: volume
            Layout.preferredWidth: root.width > 760 ? 96 : 64
            from: 0; to: 1
            live: true
            stepSize: 0.05
            value: PlayerBridge.muted ? 0 : PlayerBridge.volume
            hoverText: (v) => Math.round(v * 100) + "%"
            onMoved: PlayerBridge.volume = value
            Accessible.name: qsTr("Volume")
        }
        // The same devices button as the player bar (Unrecorded Connect, plan 10.10.5).
        ConnectButton {
            id: connectButton
            iconSize: 20
            Layout.preferredWidth: 40
            Layout.preferredHeight: 40
        }
        // The same Jam button as the player bar: start one without leaving full screen.
        JamButton {
            id: jamButton
            iconSize: 20
            Layout.preferredWidth: 40
            Layout.preferredHeight: 40
        }
        // Visualizer or cover art behind the card (ADR-0189): the same setting as Now Playing's.
        BackgroundToggle {
            id: bgToggle
            framed: false
        }
        IconButton {
            iconName: "fullscreen-exit"
            iconSize: 20
            toolTip: qsTr("Exit full screen (Esc)")
            onClicked: root.exitRequested()
        }
    }
}
