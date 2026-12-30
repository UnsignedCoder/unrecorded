import QtQuick
import YtmDesktop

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

    /** What the pages last asked to play (tests read it). */
    property string lastContext: ""
    /** Plays track maps from the pages: they become the demo queue. */
    function playTracks(tracks, from, context) {
        queue = tracks.map(t => ({ title: t.title || "", videoId: t.videoId || "",
                                   artistsText: t.artistsText || (t.artists || []).map(a => a.name).join(", "),
                                   tint: MTokens.tintFor(t.videoId || t.title || "") }))
        index = Math.max(0, Math.min(from, queue.length - 1))
        hasTrack = queue.length > 0
        playing = true
        progress = 0
        lastContext = context || ""
    }
    function togglePause() { playing = !playing }
    function next() { index = (index + 1) % Math.max(1, queue.length); progress = 0; skips += 1 }
    function previous() { index = (index + queue.length - 1) % Math.max(1, queue.length); progress = 0; skips -= 1 }
    function dismiss() { hasTrack = false; playing = false }
    function restore() { hasTrack = queue.length > 0 }
}
