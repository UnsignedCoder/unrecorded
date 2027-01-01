import QtQuick
import YtmDesktop

// Context menu for one track (plan 7.11). Set `track` (a plain track map) and popup(). Opened by
// MenuHost through ItemMenus.openTrack(); `router` (optional) enables the "Go to" entries and
// `playlistPicker` (optional) the "Add to playlist" entry.
ContextMenu {
    id: menu
    property var track: ({})
    property var router: null
    property var playlistPicker: null
    /** Set by the page that owns the list (a playlist you own): removes this row. Null hides it. */
    property var removeAction: null
    /** Label for removeAction (defaults to "Remove from this playlist"). */
    property string removeText: ""
    /** Set by the phone's Now Playing: opens the sleep timer sheet (14.8.3). Null hides the entry. */
    property var sleepTimerAction: null

    readonly property string videoId: track.videoId || ""
    readonly property var firstArtist: (track.artists || []).find(a => a && a.id) || null
    /** The playing track's rating lives in PlayerBridge (it includes this session's changes). */
    readonly property bool isCurrent: videoId !== "" && videoId === PlayerBridge.videoId
    readonly property bool liked: isCurrent ? PlayerBridge.like === "like" : track.like === "like"
    /** "queued", "downloading", "downloaded", "failed" or "". */
    property string downloadState: Actions.downloadActivity >= 0 ? (Actions.downloadStatus(videoId).state || "") : ""
    readonly property bool downloading: downloadState === "queued" || downloadState === "downloading"
    readonly property bool downloaded: Actions.downloadsRevision >= 0 && Actions.isDownloaded(videoId)
    readonly property bool unavailable: track.available === false || (PlayerBridge.unavailableRevision >= 0 && PlayerBridge.isUnavailable(videoId))

    MenuItem {
        text: qsTr("Play next")
        iconName: "play-next"
        enabled: !menu.unavailable
        onTriggered: Actions.queueTracks([menu.track], true)
    }
    MenuItem {
        text: qsTr("Add to queue")
        iconName: "queue"
        enabled: !menu.unavailable
        onTriggered: Actions.queueTracks([menu.track], false)
    }
    MenuItem {
        text: qsTr("Add to Jam")
        iconName: "add"
        shown: Jam.connection === "connected"
        onTriggered: Jam.addTracks([menu.track])
    }
    MenuItem {
        text: qsTr("Start radio")
        iconName: "radio"
        onTriggered: EngineBridge.playRadio(menu.videoId)
    }
    MenuItem {
        text: qsTr("Add to playlist…")
        iconName: "playlist-add"
        shown: menu.playlistPicker !== null
        onTriggered: menu.playlistPicker.openFor([menu.videoId], menu.track.title || "")
    }
    MenuItem {
        objectName: "removeFromPlaylistItem"
        text: menu.removeText !== "" ? menu.removeText : qsTr("Remove from this playlist")
        iconName: "remove"
        destructive: true
        shown: menu.removeAction !== null
        onTriggered: if (menu.removeAction) menu.removeAction()
    }
    MenuItem {
        objectName: "sleepTimerItem"
        text: PlayerBridge.sleepTimerActive ? qsTr("Sleep timer (on)") : qsTr("Sleep timer")
        iconName: "sleep-timer"
        shown: menu.sleepTimerAction !== null
        onTriggered: if (menu.sleepTimerAction) menu.sleepTimerAction()
    }
    MenuSeparator {}
    MenuItem {
        text: menu.liked ? qsTr("Remove from liked songs") : qsTr("Like")
        iconName: menu.liked ? "thumb-up-filled" : "thumb-up"
        enabled: EngineBridge.signedIn
        onTriggered: {
            // The current track goes through PlayerBridge so the player bar's thumb flips too
            // (optimistic, reverted with a toast on failure); others toast now, errors toast later.
            if (menu.isCurrent) {
                PlayerBridge.rate(menu.liked ? "none" : "like")
                return
            }
            EngineBridge.rateTrack(menu.videoId, menu.liked ? "none" : "like")
            EngineBridge.showToast(menu.liked ? qsTr("Removed from liked songs") : qsTr("Added to liked songs"))
        }
    }
    MenuItem {
        text: menu.downloaded ? qsTr("Remove download") : menu.downloading ? qsTr("Cancel download") : menu.downloadState === "failed" ? qsTr("Retry download") : qsTr("Download")
        iconName: menu.downloaded ? "downloaded" : menu.downloading ? "close" : "download"
        enabled: menu.downloaded || menu.downloading || (EngineBridge.signedIn && !menu.unavailable)
        onTriggered: Actions.setDownloaded(menu.track, !menu.downloaded && !menu.downloading)
    }
    MenuSeparator {}
    MenuItem {
        text: qsTr("Go to album")
        iconName: "album"
        shown: menu.router !== null && (menu.track.albumId || "") !== ""
        onTriggered: menu.router.go("album", { browseId: menu.track.albumId, title: menu.track.albumName || "" })
    }
    MenuItem {
        text: qsTr("Go to artist")
        iconName: "person"
        shown: menu.router !== null && menu.firstArtist !== null
        onTriggered: menu.router.go("artist", { channelId: menu.firstArtist.id, title: menu.firstArtist.name || "" })
    }
    MenuItem {
        text: qsTr("Copy link")
        iconName: "link"
        enabled: Actions.shareUrl("song", menu.videoId) !== ""
        onTriggered: Actions.copyShareLink("song", menu.videoId)
    }
}
