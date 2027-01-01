import QtQuick
import YtmDesktop

// The phone's ItemMenus host (14.5.4): the same ItemMenus.openTrack / openCard calls the desktop
// pages make, shown as a context sheet instead of a popup. The action lists are the desktop's
// TrackMenu and CardMenu (never popped up here). "Add to playlist" is the phone's own sheet
// (MAddToPlaylistSheet, ADR-0309), not the desktop dialog. Fills the shell's overlay layer.
Item {
    id: host
    /** The shell's navigator (Router API: go, openCard). */
    property var router: null
    property real topInset: 0
    property real bottomInset: 0
    /** MLibraryFixtures (the preview and tests): the Add to playlist sheet uses them. */
    property var fixtures: null
    readonly property alias sheet: contextSheet
    readonly property alias playlistSheet: picker

    /** A confirmation for the shell's snackbar (the Add to playlist sheet's "Added to ..."). */
    signal toast(string text, string actionText, var action)

    Component.onCompleted: ItemMenus.host = host
    Component.onDestruction: if (ItemMenus.host === host) ItemMenus.host = null

    function openTrack(track, item, x, y, extras) {
        trackMenu.track = track
        trackMenu.removeAction = extras && typeof extras.remove === "function" ? extras.remove : null
        trackMenu.removeText = extras && extras.removeText ? extras.removeText : ""
        trackMenu.sleepTimerAction = extras && typeof extras.sleepTimer === "function" ? extras.sleepTimer : null
        contextSheet.openFor(trackMenu, item, { title: track.title || "", subtitle: track.artistsText || "", artwork: track.thumbnail || "" })
    }
    function openCard(card, item, x, y) {
        if ((card.kind === "song" || card.kind === "video") && card.videoId) {
            openTrack({ videoId: card.videoId, title: card.title, thumbnail: card.thumbnail, artists: card.artists || [],
                        artistsText: (card.artists || []).map(a => a.name).join(", "), explicit: card.explicit === true }, item, x, y, null)
            return
        }
        cardMenu.card = card
        contextSheet.openFor(cardMenu, item, { title: card.title || "", subtitle: card.subtitle || "", artwork: card.thumbnail || "", round: card.kind === "artist" })
    }
    function openPlaylistPicker(ids, title) {
        picker.openFor(ids, title, null)
    }
    /** The Library's New playlist button: the sheet opens on its name field. */
    function openNewPlaylist(origin) {
        picker.openCreate(origin || null)
    }

    TrackMenu { id: trackMenu; router: host.router; playlistPicker: picker }
    CardMenu { id: cardMenu; router: host.router }
    MAddToPlaylistSheet {
        id: picker
        objectName: "addToPlaylistSheet"
        router: host.router
        fixtures: host.fixtures
        topInset: host.topInset
        bottomInset: host.bottomInset
        onToast: (text, actionText, action) => host.toast(text, actionText, action)
    }
    MContextSheet {
        id: contextSheet
        objectName: "contextSheet"
        topInset: host.topInset
        bottomInset: host.bottomInset
    }
}
