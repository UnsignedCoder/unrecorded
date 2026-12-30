import QtQuick
import YtmDesktop

// The phone's ItemMenus host (14.5.4): the same ItemMenus.openTrack / openCard calls the desktop
// pages make, shown as a context sheet instead of a popup. The action lists are the desktop's
// TrackMenu and CardMenu (never popped up here). Fills the shell's overlay layer.
Item {
    id: host
    /** The shell's navigator (Router API: go, openCard). */
    property var router: null
    property real topInset: 0
    property real bottomInset: 0
    readonly property alias sheet: contextSheet

    Component.onCompleted: ItemMenus.host = host
    Component.onDestruction: if (ItemMenus.host === host) ItemMenus.host = null

    function openTrack(track, item, x, y, extras) {
        trackMenu.track = track
        trackMenu.removeAction = extras && typeof extras.remove === "function" ? extras.remove : null
        trackMenu.removeText = extras && extras.removeText ? extras.removeText : ""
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
        // TODO(14.6): an "Add to playlist" sheet; the desktop dialog stands in until then.
        picker.openFor(ids, title)
    }

    TrackMenu { id: trackMenu; router: host.router; playlistPicker: picker }
    CardMenu { id: cardMenu; router: host.router }
    PlaylistPicker { id: picker }
    MContextSheet {
        id: contextSheet
        objectName: "contextSheet"
        topInset: host.topInset
        bottomInset: host.bottomInset
    }
}
