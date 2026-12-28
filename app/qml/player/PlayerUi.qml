pragma Singleton
import QtQuick

// View state of the player surfaces (7.1 to 7.13), shared by the player bar, Now Playing,
// the queue panel and the mini player. Kept in QML on purpose: it's pure view state, and a
// skin's PlayerBar can open the same surfaces through it. The shell sets `router`.
QtObject {
    id: ui
    /** The shell's Router (AppShell sets it when it completes). */
    property var router: null
    /** Now Playing covers the content area. */
    property bool nowPlayingOpen: false
    /** Now Playing tab: 0 Up next, 1 Lyrics, 2 Related. */
    property int nowPlayingTab: 0
    /** Lyrics fill Now Playing (8.4.1 full-screen mode). */
    property bool lyricsFullScreen: false
    /**
     * Full-screen lyrics fully cover the window (the morph has finished): the title bar and the
     * player bar hide, and Now Playing's own background and side-panel lyrics pause. Set by
     * Now Playing from its full-screen layer; false again the moment the exit morph starts.
     */
    property bool lyricsImmersive: false
    /** The share card editor is open over Now Playing (8.5). */
    property bool lyricsShareOpen: false
    /** The queue drawer is open. */
    property bool queueOpen: false
    /** The always-on-top mini player window is shown. */
    property bool miniPlayerOpen: false

    // Now Playing has its own Up next tab, so the drawer gives way to it.
    onNowPlayingOpenChanged: {
        if (nowPlayingOpen) {
            queueOpen = false
        } else {
            lyricsFullScreen = false
            lyricsShareOpen = false
        }
    }
    onQueueOpenChanged: if (queueOpen) nowPlayingOpen = false

    function toggleNowPlaying() { nowPlayingOpen = !nowPlayingOpen }
    function toggleQueue() { queueOpen = !queueOpen }
    function toggleMiniPlayer() { miniPlayerOpen = !miniPlayerOpen }

    /** Opens an artist page (and leaves Now Playing so the page is visible). */
    function openArtist(channelId, name) {
        if (!router || !channelId) return
        nowPlayingOpen = false
        router.go("artist", { channelId: channelId, title: name || "" })
    }
    /** Opens an album page. */
    function openAlbum(browseId, name) {
        if (!router || !browseId) return
        nowPlayingOpen = false
        router.go("album", { browseId: browseId, title: name || "" })
    }
    /** Opens what the queue is playing from ({kind, id, title} from PlayerBridge.queueContext). */
    function openContext(context) {
        if (!router || !context || !context.id) return
        nowPlayingOpen = false
        queueOpen = false
        switch (context.kind) {
        case "playlist": router.go("playlist", { playlistId: String(context.id).replace(/^VL/, ""), title: context.title }); break
        case "album": router.go("album", { browseId: context.id, title: context.title }); break
        case "artist": router.go("artist", { channelId: context.id, title: context.title }); break
        }
    }
    /** "Playing from …" text for a queue context. */
    function contextLabel(context) {
        if (!context) return ""
        if (context.title) return qsTr("Playing from %1").arg(context.title)
        if (context.kind === "radio") return qsTr("Playing from radio")
        return ""
    }
    function formatTime(ms) {
        const s = Math.max(0, Math.floor(ms / 1000))
        const h = Math.floor(s / 3600)
        const m = Math.floor((s % 3600) / 60)
        const sec = String(s % 60).padStart(2, "0")
        return h > 0 ? h + ":" + String(m).padStart(2, "0") + ":" + sec : m + ":" + sec
    }
}
