import QtQuick
import YtmDesktop

// Responsive grid of cards (library albums/artists/playlists, moods). Columns follow the width.
GridView {
    id: root
    property real minArtSize: 160
    signal cardOpened(var card)
    signal cardMenu(var card, real x, real y)

    readonly property int columns: Math.max(1, Math.floor(width / (minArtSize + Theme.spacing.l)))
    cellWidth: Math.floor(width / columns)
    cellHeight: cellWidth - Theme.spacing.l + 64
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    reuseItems: true
    keyNavigationEnabled: true

    delegate: Item {
        id: cell
        required property var model
        width: root.cellWidth
        height: root.cellHeight
        Card {
            // Rows from VariantListModel expose their map keys as roles; rebuild the card map.
            card: ({ kind: cell.model.kind, title: cell.model.title, subtitle: cell.model.subtitle, browseId: cell.model.browseId,
                     playlistId: cell.model.playlistId, videoId: cell.model.videoId, thumbnail: cell.model.thumbnail })
            artSize: root.cellWidth - Theme.spacing.l
            onOpened: (c) => root.cardOpened(c)
            onMenuRequested: (c, x, y) => root.cardMenu(c, x, y)
        }
    }
}
