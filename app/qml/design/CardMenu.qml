import QtQuick
import YtmDesktop

// Context menu for a card that isn't a single track (plan 7.11): album, single, playlist, artist,
// mood. Songs and videos open TrackMenu instead (MenuHost decides). Set `card` and popup().
ContextMenu {
    id: menu
    property var card: ({})
    property var router: null

    readonly property string kind: card.kind || ""
    readonly property bool collection: kind === "album" || kind === "single" || kind === "playlist"
    /** The id the share link and the queue actions use for this kind. */
    readonly property string itemId: kind === "playlist" ? (card.playlistId || String(card.browseId || "").replace(/^VL/, ""))
                                                         : (card.browseId || "")
    readonly property var firstArtist: (card.artists || []).find(a => a && a.id) || null

    MenuItem {
        text: qsTr("Open")
        iconName: "chevron-right"
        visible: menu.router !== null
        onTriggered: menu.router.openCard(menu.card)
    }
    MenuItem {
        text: qsTr("Play next")
        iconName: "play-next"
        visible: menu.collection
        onTriggered: Actions.queueCollection(menu.kind, menu.itemId, true)
    }
    MenuItem {
        text: qsTr("Add to queue")
        iconName: "queue"
        visible: menu.collection
        onTriggered: Actions.queueCollection(menu.kind, menu.itemId, false)
    }
    MenuItem {
        text: qsTr("Start radio")
        iconName: "radio"
        visible: (menu.card.videoId || "") !== ""
        onTriggered: EngineBridge.playRadio(menu.card.videoId)
    }
    MenuItem {
        text: qsTr("Go to artist")
        iconName: "person"
        visible: menu.router !== null && menu.kind !== "artist" && menu.firstArtist !== null
        onTriggered: menu.router.go("artist", { channelId: menu.firstArtist.id, title: menu.firstArtist.name || "" })
    }
    MenuItem {
        text: qsTr("Copy link")
        iconName: "link"
        visible: Actions.shareUrl(menu.kind, menu.itemId) !== ""
        onTriggered: Actions.copyShareLink(menu.kind, menu.itemId)
    }
}
