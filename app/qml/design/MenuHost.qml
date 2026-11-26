import QtQuick
import YtmDesktop

// Shows the shared TrackMenu / CardMenu / PlaylistPicker (plan 7.11). The shell creates one,
// filling the window, and registers it as ItemMenus.host; everything else goes through ItemMenus.
Item {
    id: host
    property var router: null

    Component.onCompleted: ItemMenus.host = host
    Component.onDestruction: if (ItemMenus.host === host) ItemMenus.host = null

    function popupAt(menu, item, x, y) {
        // No Qt.point here: the `Qt` global fails at runtime in this static module (QT_UI.md, 6.4).
        const p = item ? item.mapToItem(host, x, y) : ({ x: x, y: y })
        menu.popup(p.x, p.y)
    }
    function openTrack(track, item, x, y) {
        cardMenu.close()
        trackMenu.track = track
        popupAt(trackMenu, item, x, y)
    }
    function openCard(card, item, x, y) {
        if ((card.kind === "song" || card.kind === "video") && card.videoId) {
            openTrack({ videoId: card.videoId, title: card.title, thumbnail: card.thumbnail, artists: card.artists || [],
                        artistsText: (card.artists || []).map(a => a.name).join(", "), explicit: card.explicit === true }, item, x, y)
            return
        }
        trackMenu.close()
        cardMenu.card = card
        popupAt(cardMenu, item, x, y)
    }

    TrackMenu { id: trackMenu; router: host.router; playlistPicker: picker }
    CardMenu { id: cardMenu; router: host.router }
    PlaylistPicker { id: picker }
}
