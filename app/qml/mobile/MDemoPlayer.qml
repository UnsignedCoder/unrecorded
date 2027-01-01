import QtQuick
import YtmDesktop

// A stand-in player for the preview and the tests (ADR-0281): the members the mini player, Now
// Playing, the queue sheet and the lyrics read from MPlayerSource, over MDemoContent's made-up
// queue. No engine, no audio: the playhead only moves when something seeks (or `running` is set).
QtObject {
    id: root
    property var queue: []
    property int index: 0
    property bool hasTrack: queue.length > 0
    property bool playing: true
    property bool loading: false
    /** The playing row (kept in step by syncTrack(), not a binding: ListModel rows are live objects). */
    property var track: ({})
    readonly property string videoId: track.videoId || ""
    readonly property string title: track.title || ""
    readonly property string artistsText: track.artistsText || ""
    readonly property string thumbnail: ""
    readonly property color tint: track.tint || "#444444"
    /** The made-up track length (a track property, not an animation). */
    readonly property real trackLengthMs: 221000
    property real duration: root.trackLengthMs
    property real position: 0.35 * duration
    readonly property real progress: duration > 0 ? position / duration : 0
    readonly property bool seekable: hasTrack && duration > 0
    property string like: "none"
    property bool shuffle: false
    property string repeat: "off"
    property string contextLabel: qsTr("Playing from %1").arg("Quick picks")
    property bool contextOpenable: true
    property int contextOpened: 0
    /** The lyrics are pinned to `position` (no engine clock here). */
    readonly property bool lyricsFollowPosition: true
    /** Made-up lyrics for the current track: synced, plain (the third track) or none (the second). */
    readonly property var lyrics: videoId === "demo2" ? null : videoId === "demo3" ? plainLyrics : syncedLyrics
    property var plainLyrics: ({
        synced: false,
        attribution: "Lyrics: made up for the preview",
        lines: [
            { text: "Glass on every side of us" }, { text: "Green light coming through" }, { text: "Nothing here is hidden" },
            { text: "Nothing to undo" }, { text: "" }, { text: "Water it and wait" }, { text: "Water it and wait" },
            { text: "Something always grows here" }, { text: "Even when it's late" }
        ]
    })
    property var syncedLyrics: ({
        synced: true,
        attribution: "Lyrics: made up for the preview",
        lines: [
            { text: "Paper lanterns on the water", startMs: 8000, endMs: 14000 },
            { text: "Drifting out beyond the pier", startMs: 14000, endMs: 20000 },
            { text: "Every light a little promise", startMs: 20000, endMs: 26000 },
            { text: "That the morning's almost here", startMs: 26000, endMs: 32000 },
            { text: "", startMs: 32000, endMs: 36000 },
            { text: "Hold on, hold on", startMs: 36000, endMs: 41000, verse: 1 },
            { text: "The tide is turning slow", startMs: 41000, endMs: 47000, verse: 1 },
            { text: "Hold on, hold on", startMs: 47000, endMs: 52000, verse: 1 },
            { text: "We'll follow where they go", startMs: 52000, endMs: 58000, verse: 1 },
            { text: "Ink-dark sky and salt-white breakers", startMs: 66000, endMs: 72000, verse: 2 },
            { text: "Someone singing from the shore", startMs: 72000, endMs: 78000, verse: 2 },
            { text: "All the names we wrote in candle", startMs: 78000, endMs: 84000, verse: 2 },
            { text: "Floating home to us once more", startMs: 84000, endMs: 90000, verse: 2 },
            { text: "Hold on, hold on", startMs: 90000, endMs: 95000, verse: 3 },
            { text: "The tide is turning slow", startMs: 95000, endMs: 101000, verse: 3 },
            { text: "Hold on, hold on", startMs: 101000, endMs: 106000, verse: 3 },
            { text: "We'll follow where they go", startMs: 106000, endMs: 112000, verse: 3 }
        ]
    })
    property int skips: 0

    // --- Sleep timer: the requests are shown as if the engine had taken them (no countdown) ---
    property string sleepTimerMode: "off"
    property real sleepTimerRemaining: 0
    readonly property bool sleepTimerActive: sleepTimerMode !== "off"
    function startSleepTimer(minutes) { sleepTimerMode = "duration"; sleepTimerRemaining = minutes * 60000 }
    function sleepAtEndOfTrack() { sleepTimerMode = "endOfTrack"; sleepTimerRemaining = Math.max(0, duration - position) }
    function cancelSleepTimer() { sleepTimerMode = "off"; sleepTimerRemaining = 0 }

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
        position = 0
        lastContext = context || ""
    }
    function togglePause() { playing = !playing }
    function next() { index = (index + 1) % Math.max(1, queueModel.count); position = 0; skips += 1 }
    function previous() { index = (index + queueModel.count - 1) % Math.max(1, queueModel.count); position = 0; skips -= 1 }
    function seek(ms) { position = Math.max(0, Math.min(duration, ms)) }
    function toggleLike() { like = like === "like" ? "none" : "like" }
    function toggleDislike() { like = like === "dislike" ? "none" : "dislike" }
    function toggleShuffle() { shuffle = !shuffle }
    function cycleRepeat() { repeat = repeat === "off" ? "all" : repeat === "all" ? "one" : "off" }
    function dismiss() { hasTrack = false; playing = false }
    function restore() { hasTrack = queueModel.count > 0 }
    function openContext() { contextOpened += 1 }

    // --- The queue: the same calls as MPlayerSource, over a ListModel ---
    property ListModel queueModel: ListModel {}
    readonly property int queueCurrent: index
    readonly property int queueCount: queueModel.count
    property var upNext: ({})
    function syncTrack() {
        const n = queueModel.count
        track = hasTrack && n > 0 ? queueModel.get(index % n) : ({})
        upNext = index + 1 < n ? queueModel.get(index + 1) : ({})
    }
    onIndexChanged: syncTrack()
    onHasTrackChanged: syncTrack()
    onQueueRevisionChanged: syncTrack()
    property int queueRevision: 0
    onQueueChanged: fill()
    Component.onCompleted: fill()
    function fill() {
        queueModel.clear()
        for (const t of queue)
            queueModel.append({ videoId: t.videoId || "", title: t.title || "", artistsText: t.artistsText || "", durationLabel: t.durationLabel || "", thumbnail: "", tint: String(t.tint || "#444444") })
        queueRevision += 1
    }
    function queueTrack(i) { return i >= 0 && i < queueModel.count ? queueModel.get(i) : ({}) }
    function playQueueIndex(i) { if (i >= 0 && i < queueModel.count) { index = i; position = 0 } }
    function queueMove(from, to) {
        if (from === to || from < 0 || to < 0 || from >= queueModel.count || to >= queueModel.count)
            return
        queueModel.move(from, to, 1)
        // The playing row keeps playing wherever it goes.
        if (from === index) index = to
        else if (from < index && to >= index) index -= 1
        else if (from > index && to <= index) index += 1
        queueRevision += 1
    }
    function copyRow(i) {
        const r = queueModel.get(i)
        return { videoId: r.videoId, title: r.title, artistsText: r.artistsText, durationLabel: r.durationLabel, thumbnail: r.thumbnail, tint: r.tint }
    }
    function queueRemove(i) {
        if (i < 0 || i >= queueModel.count || i === index)
            return null
        const removed = { track: copyRow(i), index: i }
        queueModel.remove(i, 1)
        if (i < index) index -= 1
        queueRevision += 1
        return removed
    }
    function queueRestore(removed) {
        if (!removed || !removed.track)
            return
        const at = Math.min(removed.index, queueModel.count)
        queueModel.insert(at, removed.track)
        if (at <= index) index += 1
        queueRevision += 1
    }
    function queueClear() {
        const before = [], after = []
        for (let i = 0; i < queueModel.count; ++i) {
            if (i < index) before.push(copyRow(i))
            else if (i > index) after.push(copyRow(i))
        }
        const keep = copyRow(index)
        queueModel.clear()
        queueModel.append(keep)
        index = 0
        queueRevision += 1
        return { before: before, after: after }
    }
    function queueRestoreAll(cleared) {
        if (!cleared)
            return
        for (let i = 0; i < cleared.before.length; ++i)
            queueModel.insert(i, cleared.before[i])
        index = cleared.before.length
        for (const t of cleared.after)
            queueModel.append(t)
        queueRevision += 1
    }
}
