import QtQuick
import YtmDesktop

// What the phone's player surfaces show and drive (14.5.5): PlayerBridge by default. The desktop
// preview and the tests give the mini player another object with the same members (a demo
// player), so it can be seen and exercised without an engine.
QtObject {
    readonly property bool hasTrack: PlayerBridge.hasTrack
    readonly property string title: PlayerBridge.track.title || ""
    readonly property string artistsText: PlayerBridge.track.artistsText || ""
    readonly property string thumbnail: PlayerBridge.track.thumbnail || ""
    readonly property bool playing: PlayerBridge.playing
    readonly property bool loading: PlayerBridge.state === "loading" || PlayerBridge.state === "buffering"
    readonly property real progress: PlayerBridge.duration > 0 ? PlayerBridge.position / PlayerBridge.duration : 0
    readonly property var track: PlayerBridge.track

    /** Plays a list of track maps from `index` (a shelf, a search result). */
    function playTracks(tracks, index, context) { EngineBridge.playTracks(tracks, index, context || "") }
    function togglePause() { PlayerBridge.togglePause() }
    function next() { PlayerBridge.next() }
    function previous() { PlayerBridge.previous() }
    /** Swipe down while paused: the queue is cleared (the shell offers Undo). */
    function dismiss() { PlayerBridge.stop() }
}
