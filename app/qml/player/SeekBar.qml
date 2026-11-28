import QtQuick
import YtmDesktop

// The seek bar shared by the player bar, Now Playing and the mini player (7.1.3): the played
// part, the downloaded ranges behind it, a hover tooltip with the time under the pointer, and
// a seek on release (or per arrow key) so a drag sends one command, not a storm.
// Unrecorded Connect (ADR-0205): while another device plays, it shows and seeks that device.
Slider {
    id: control
    readonly property bool remote: Connect.remoteActive
    readonly property real remoteDuration: remote ? (Connect.remoteDevice.durationMs || 0) : 0
    from: 0
    to: Math.max(1, remote ? remoteDuration : PlayerBridge.duration)
    value: pressed ? value : (remote ? Connect.remotePositionMs : PlayerBridge.position)
    bufferedRanges: remote ? [] : PlayerBridge.bufferedRanges
    enabled: remote ? remoteDuration > 0 : (PlayerBridge.hasTrack && PlayerBridge.duration > 0 && !PlayerBridge.ad)
    hoverText: (v) => PlayerUi.formatTime(v)
    stepSize: 5000 // arrow keys skip 5 s
    Accessible.name: qsTr("Seek")
    // A drag or click ends with release: seek once to where it was let go.
    onPressedChanged: if (!pressed) seekTo(Math.round(valueAt(position)))
    // Keyboard and wheel moves aren't presses.
    onMoved: if (!pressed) seekTo(Math.round(value))
    function seekTo(ms) {
        if (remote)
            Connect.remoteSeek(ms)
        else
            PlayerBridge.seek(ms)
    }
}
