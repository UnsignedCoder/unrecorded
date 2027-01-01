import QtQuick
import YtmDesktop

// What the phone's player surfaces show and drive (14.5.5, 14.6.5): PlayerBridge and the engine's
// queue (QueueListModel) by default. The desktop preview and the tests give the shell another
// object with the same members (MDemoPlayer), so everything can be seen and exercised without an
// engine. Now Playing, the queue sheet and the lyrics screen read only these members.
QtObject {
    id: root
    readonly property bool hasTrack: PlayerBridge.hasTrack
    readonly property string videoId: PlayerBridge.videoId
    readonly property string title: PlayerBridge.track.title || ""
    readonly property string artistsText: PlayerBridge.track.artistsText || ""
    readonly property string thumbnail: PlayerBridge.track.thumbnail || ""
    readonly property bool playing: PlayerBridge.playing
    readonly property bool loading: PlayerBridge.state === "loading" || PlayerBridge.state === "buffering"
    readonly property real progress: PlayerBridge.duration > 0 ? PlayerBridge.position / PlayerBridge.duration : 0
    readonly property var track: PlayerBridge.track
    /** Playhead and length, ms. */
    readonly property real position: PlayerBridge.position
    readonly property real duration: root.bridgeDuration
    readonly property real bridgeDuration: PlayerBridge.duration
    /** Seeking makes sense (a known length, not an ad). */
    readonly property bool seekable: PlayerBridge.hasTrack && PlayerBridge.duration > 0 && !PlayerBridge.ad
    /** "like", "dislike" or "none". */
    readonly property string like: PlayerBridge.like
    readonly property bool shuffle: PlayerBridge.shuffle
    /** "off", "all" or "one". */
    readonly property string repeat: PlayerBridge.repeat
    /** "Playing from …" (empty when the queue has no named source). */
    readonly property string contextLabel: PlayerUi.contextLabel(PlayerBridge.queueContext)
    /** The queue can open what it plays from (a playlist, album or artist). */
    readonly property bool contextOpenable: !!(PlayerBridge.queueContext && PlayerBridge.queueContext.id)
    /** The lyrics follow the engine's clock (the demo player pins them to `position`). */
    readonly property bool lyricsFollowPosition: false

    // --- Sleep timer (14.8.3, Engine API v22, ADR-0346) ---
    readonly property bool sleepTimerActive: PlayerBridge.sleepTimerActive
    /** "off", "duration" or "endOfTrack". */
    readonly property string sleepTimerMode: PlayerBridge.sleepTimerMode
    /** Time left, ms (end of track: of the song). */
    readonly property real sleepTimerRemaining: PlayerBridge.sleepTimerRemaining
    function startSleepTimer(minutes) { PlayerBridge.startSleepTimer(minutes) }
    function sleepAtEndOfTrack() { PlayerBridge.sleepAtEndOfTrack() }
    function cancelSleepTimer() { PlayerBridge.cancelSleepTimer() }

    // --- The queue (the sheet's list and its edits) ---
    /** Rows for the queue list (track roles; `current` marks the playing one). */
    readonly property QueueListModel queueModel: QueueListModel {
        onRefreshed: root.upNext = root.queueTrack(currentIndex + 1)
    }
    readonly property int queueCurrent: queueModel.currentIndex
    readonly property int queueCount: queueModel.count
    /** The track after the current one ({} when there is none). */
    property var upNext: queueTrack(queueModel.currentIndex + 1)

    /** Plays a list of track maps from `index` (a shelf, a search result). */
    function playTracks(tracks, index, context) { EngineBridge.playTracks(tracks, index, context || "") }
    function togglePause() { PlayerBridge.togglePause() }
    function next() { PlayerBridge.next() }
    function previous() { PlayerBridge.previous() }
    function seek(ms) { PlayerBridge.seek(Math.round(ms)) }
    function toggleLike() { PlayerBridge.toggleLike() }
    function toggleDislike() { PlayerBridge.toggleDislike() }
    function toggleShuffle() { PlayerBridge.shuffle = !PlayerBridge.shuffle }
    function cycleRepeat() { PlayerBridge.cycleRepeat() }
    /** Swipe down while paused: the queue is cleared (the shell offers Undo). */
    function dismiss() { PlayerBridge.stop() }
    /** Opens what the queue plays from (the shell has closed Now Playing first). */
    function openContext() { PlayerUi.openContext(PlayerBridge.queueContext) }

    function queueTrack(i) { return i >= 0 && i < queueModel.count ? queueModel.get(i) : ({}) }
    function playQueueIndex(i) { queueModel.playIndex(i) }
    function queueMove(from, to) { queueModel.move(from, to) }
    /** Removes row i and returns what Undo needs to put it back. */
    function queueRemove(i) {
        const removed = { track: queueTrack(i), index: i }
        queueModel.remove(i)
        return removed
    }
    /** Undo of queueRemove: the track goes back to its old place. */
    function queueRestore(removed) {
        if (!removed || !removed.track || !removed.track.videoId)
            return
        queueModel.addToQueue([removed.track])
        queueModel.move(queueModel.count - 1, Math.min(removed.index, queueModel.count - 1))
    }
    /** Clears every row but the playing one; returns what Undo needs. */
    function queueClear() {
        const before = [], after = []
        for (let i = 0; i < queueModel.count; ++i) {
            if (i < queueModel.currentIndex)
                before.push(queueModel.get(i))
            else if (i > queueModel.currentIndex)
                after.push(queueModel.get(i))
        }
        queueModel.clearUpcoming()
        return { before: before, after: after }
    }
    /** Undo of queueClear: the rows come back around the playing track, in their order. */
    function queueRestoreAll(cleared) {
        if (!cleared)
            return
        const all = cleared.before.concat(cleared.after)
        if (all.length === 0)
            return
        queueModel.addToQueue(all)
        if (cleared.before.length > 0)
            queueModel.move(0, cleared.before.length) // the playing track back after the earlier ones
    }
}
