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
    // A library sync or an edit arrives as a diff (ADR-0180): cards fade in and out, the rest slide.
    add: Transition {
        objectName: "gridAdd"
        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.list; easing.type: Easing.OutCubic }
        NumberAnimation { property: "scale"; from: 0.94; to: 1; duration: Theme.motion.list; easing.type: Easing.OutCubic }
    }
    remove: Transition {
        NumberAnimation { property: "opacity"; to: 0; duration: Theme.motion.list }
        NumberAnimation { property: "scale"; to: 0.94; duration: Theme.motion.list }
    }
    displaced: Transition {
        NumberAnimation { properties: "x,y"; duration: Theme.motion.list; easing.type: Easing.OutCubic }
        NumberAnimation { properties: "opacity,scale"; to: 1; duration: Theme.motion.list }
    }
    move: Transition {
        NumberAnimation { properties: "x,y"; duration: Theme.motion.list; easing.type: Easing.OutCubic }
        NumberAnimation { properties: "opacity,scale"; to: 1; duration: Theme.motion.list }
    }
    // One Tab stop for the whole grid; the arrow keys move between cards (9.8).
    activeFocusOnTab: true
    Accessible.role: Accessible.List

    delegate: FocusScope {
        id: cell
        required property var model
        required property int index
        width: root.cellWidth
        height: root.cellHeight
        focus: GridView.isCurrentItem
        Card {
            rovingFocus: true
            focus: true
            onActiveFocusChanged: if (activeFocus) root.currentIndex = cell.index
            // Rows from VariantListModel expose their map keys as roles; rebuild the card map.
            card: ({ kind: cell.model.kind, title: cell.model.title, subtitle: cell.model.subtitle, browseId: cell.model.browseId,
                     playlistId: cell.model.playlistId, videoId: cell.model.videoId, thumbnail: cell.model.thumbnail })
            artSize: root.cellWidth - Theme.spacing.l
            onOpened: (c) => root.cardOpened(c)
            onMenuRequested: (c, x, y) => root.cardMenu(c, x, y)
        }
    }
}
