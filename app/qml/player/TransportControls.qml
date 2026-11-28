import QtQuick
import YtmDesktop

// Shuffle, previous, play/pause, next, repeat (off → all → one), shared by the player bar,
// Now Playing and the mini player. `compact` drops shuffle/repeat and shrinks the buttons.
// Unrecorded Connect (ADR-0205): while another device plays, previous, play/pause and next act on
// that device; shuffle and repeat stay with the device that plays (shown, not changed, here).
Row {
    id: root
    property bool compact: false
    readonly property bool remote: Connect.remoteActive
    readonly property bool remotePlaying: remote && Connect.remoteDevice.state === "playing"
    readonly property int buttonSize: compact ? 32 : 40
    spacing: compact ? Theme.spacing.xs : Theme.spacing.s

    IconButton {
        visible: !root.compact
        enabled: !root.remote
        anchors.verticalCenter: parent.verticalCenter
        iconName: "shuffle"
        active: PlayerBridge.shuffle
        toolTip: PlayerBridge.shuffle ? qsTr("Shuffle on") : qsTr("Shuffle off")
        onClicked: PlayerBridge.shuffle = !PlayerBridge.shuffle
    }
    IconButton {
        anchors.verticalCenter: parent.verticalCenter
        width: root.buttonSize; height: root.buttonSize
        iconSize: root.compact ? 18 : 22
        iconName: "skip-previous"
        enabled: root.remote || PlayerBridge.hasTrack
        toolTip: qsTr("Previous")
        onClicked: root.remote ? Connect.remotePrevious() : PlayerBridge.previous()
    }
    IconButton {
        id: playButton
        anchors.verticalCenter: parent.verticalCenter
        objectName: "transportPlay"
        iconName: (root.remote ? root.remotePlaying : PlayerBridge.playing) ? "pause" : "play"
        variant: "filled"
        width: root.compact ? 36 : 44
        height: width
        iconSize: root.compact ? 20 : 24
        enabled: root.remote || PlayerBridge.hasTrack
        toolTip: root.remote ? (root.remotePlaying ? qsTr("Pause on %1").arg(Connect.remoteDevice.name) : qsTr("Play on %1").arg(Connect.remoteDevice.name))
                             : PlayerBridge.playing ? qsTr("Pause (Space)") : qsTr("Play (Space)")
        onClicked: root.remote ? Connect.remoteTogglePause() : PlayerBridge.togglePause()
        // The click was taken; the stream is still on its way (ADR-0039).
        Spinner {
            anchors.centerIn: parent
            size: parent.width + 6
            visible: !root.remote && (PlayerBridge.state === "loading" || PlayerBridge.state === "buffering")
        }
    }
    IconButton {
        anchors.verticalCenter: parent.verticalCenter
        width: root.buttonSize; height: root.buttonSize
        iconSize: root.compact ? 18 : 22
        iconName: "skip-next"
        enabled: root.remote || PlayerBridge.hasTrack
        toolTip: qsTr("Next")
        onClicked: root.remote ? Connect.remoteNext() : PlayerBridge.next()
    }
    IconButton {
        visible: !root.compact
        enabled: !root.remote
        anchors.verticalCenter: parent.verticalCenter
        iconName: PlayerBridge.repeat === "one" ? "repeat-one" : "repeat"
        active: PlayerBridge.repeat !== "off"
        toolTip: PlayerBridge.repeat === "all" ? qsTr("Repeat all") : PlayerBridge.repeat === "one" ? qsTr("Repeat one") : qsTr("Repeat off")
        onClicked: PlayerBridge.cycleRepeat()
    }
}
