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
    function openTrack(track, item, x, y, extras) {
        cardMenu.close()
        trackMenu.track = track
        trackMenu.removeAction = extras && typeof extras.remove === "function" ? extras.remove : null
        trackMenu.removeText = extras && extras.removeText ? extras.removeText : ""
        popupAt(trackMenu, item, x, y)
    }
    function openCard(card, item, x, y) {
        if ((card.kind === "song" || card.kind === "video") && card.videoId) {
            openTrack({ videoId: card.videoId, title: card.title, thumbnail: card.thumbnail, artists: card.artists || [],
                        artistsText: (card.artists || []).map(a => a.name).join(", "), explicit: card.explicit === true }, item, x, y, null)
            return
        }
        trackMenu.close()
        cardMenu.card = card
        popupAt(cardMenu, item, x, y)
    }

    function openPlaylistPicker(ids, title) {
        trackMenu.close()
        cardMenu.close()
        picker.openFor(ids, title)
    }

    TrackMenu { id: trackMenu; router: host.router; playlistPicker: picker }
    CardMenu { id: cardMenu; router: host.router }
    PlaylistPicker { id: picker; duplicatePrompt: duplicateDialog }

    // "Already in this playlist": add anyway, add only the new ones (several songs), or cancel.
    Dialog {
        id: duplicateDialog
        objectName: "playlistDuplicateDialog"
        property var playlist: ({})
        property var ids: []
        property var duplicates: []
        property string itemTitle: ""
        readonly property int newCount: ids.length - duplicates.length

        function ask(pl, allIds, dups, title) {
            playlist = pl
            ids = allIds
            duplicates = dups
            itemTitle = title || ""
            open()
        }

        title: qsTr("Already in “%1”").arg(playlist.title || "")
        acceptText: qsTr("Add anyway")
        rejectText: qsTr("Cancel")
        onAccepted: Actions.addToPlaylist(playlist.playlistId, playlist.title, ids)

        Column {
            width: 420
            spacing: Theme.spacing.m
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                text: duplicateDialog.ids.length === 1
                      ? (duplicateDialog.itemTitle !== "" ? qsTr("“%1” is already in this playlist. Add it again?").arg(duplicateDialog.itemTitle)
                                                         : qsTr("This song is already in this playlist. Add it again?"))
                      : qsTr("%1 of these %2 songs are already in this playlist.").arg(duplicateDialog.duplicates.length).arg(duplicateDialog.ids.length)
            }
            Button {
                objectName: "addOnlyNewButton"
                visible: duplicateDialog.newCount > 0 && duplicateDialog.duplicates.length > 0
                variant: "tonal"
                text: qsTr("Add only the %n new one(s)", "", duplicateDialog.newCount)
                onClicked: {
                    const fresh = duplicateDialog.ids.filter(id => duplicateDialog.duplicates.indexOf(id) < 0)
                    duplicateDialog.close()
                    Actions.addToPlaylist(duplicateDialog.playlist.playlistId, duplicateDialog.playlist.title, fresh)
                }
            }
        }
    }
}
