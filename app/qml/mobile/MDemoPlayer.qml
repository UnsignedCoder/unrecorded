import QtQuick

// A stand-in player for the preview and the tests (ADR-0281): the members the mini player and
// Now Playing read from MPlayerSource, over MDemoContent's made-up queue. No engine, no audio.
QtObject {
    id: player
    property var queue: []
    property int index: 0
    property bool hasTrack: queue.length > 0
    property bool playing: true
    property bool loading: false
    property real progress: 0.35
    readonly property var track: hasTrack ? queue[index % queue.length] : ({})
    readonly property string title: track.title || ""
    readonly property string artistsText: track.artistsText || ""
    readonly property string thumbnail: ""
    readonly property color tint: track.tint || "#444444"
    property int skips: 0

    function togglePause() { playing = !playing }
    function next() { index = (index + 1) % Math.max(1, queue.length); progress = 0; skips += 1 }
    function previous() { index = (index + queue.length - 1) % Math.max(1, queue.length); progress = 0; skips -= 1 }
    function dismiss() { hasTrack = false; playing = false }
    function restore() { hasTrack = queue.length > 0 }
}
