import QtQuick
import YtmDesktop

// Shuffle, previous, play/pause, next, repeat (off → all → one), shared by the player bar,
// Now Playing and the mini player. `compact` drops shuffle/repeat and shrinks the buttons.
Row {
    id: root
    property bool compact: false
    readonly property int buttonSize: compact ? 32 : 40
    spacing: compact ? Theme.spacing.xs : Theme.spacing.s

    IconButton {
        visible: !root.compact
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
        enabled: PlayerBridge.hasTrack
        toolTip: qsTr("Previous")
        onClicked: PlayerBridge.previous()
    }
    IconButton {
        id: playButton
        anchors.verticalCenter: parent.verticalCenter
        iconName: PlayerBridge.playing ? "pause" : "play"
        variant: "filled"
        width: root.compact ? 36 : 44
        height: width
        iconSize: root.compact ? 20 : 24
        enabled: PlayerBridge.hasTrack
        toolTip: PlayerBridge.playing ? qsTr("Pause (Space)") : qsTr("Play (Space)")
        onClicked: PlayerBridge.togglePause()
        // The click was taken; the stream is still on its way (ADR-0039).
        Spinner {
            anchors.centerIn: parent
            size: parent.width + 6
            visible: PlayerBridge.state === "loading" || PlayerBridge.state === "buffering"
        }
    }
    IconButton {
        anchors.verticalCenter: parent.verticalCenter
        width: root.buttonSize; height: root.buttonSize
        iconSize: root.compact ? 18 : 22
        iconName: "skip-next"
        enabled: PlayerBridge.hasTrack
        toolTip: qsTr("Next")
        onClicked: PlayerBridge.next()
    }
    IconButton {
        visible: !root.compact
        anchors.verticalCenter: parent.verticalCenter
        iconName: PlayerBridge.repeat === "one" ? "repeat-one" : "repeat"
        active: PlayerBridge.repeat !== "off"
        toolTip: PlayerBridge.repeat === "all" ? qsTr("Repeat all") : PlayerBridge.repeat === "one" ? qsTr("Repeat one") : qsTr("Repeat off")
        onClicked: PlayerBridge.cycleRepeat()
    }
}
