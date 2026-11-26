import QtQuick
import YtmDesktop

// The seek bar shared by the player bar, Now Playing and the mini player (7.1.3): the played
// part, the downloaded ranges behind it, a hover tooltip with the time under the pointer, and
// a seek on release (or per arrow key) so a drag sends one command, not a storm.
Slider {
    id: control
    from: 0
    to: Math.max(1, PlayerBridge.duration)
    value: pressed ? value : PlayerBridge.position
    bufferedRanges: PlayerBridge.bufferedRanges
    enabled: PlayerBridge.hasTrack && PlayerBridge.duration > 0 && !PlayerBridge.ad
    hoverText: (v) => PlayerUi.formatTime(v)
    stepSize: 5000 // arrow keys skip 5 s
    Accessible.name: qsTr("Seek")
    // A drag or click ends with release: seek once to where it was let go.
    onPressedChanged: if (!pressed) PlayerBridge.seek(Math.round(valueAt(position)))
    // Keyboard and wheel moves aren't presses.
    onMoved: if (!pressed) PlayerBridge.seek(Math.round(value))
}
