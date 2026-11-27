import QtQuick
import YtmDesktop

// A titled shelf of songs laid out as columns of `rowsPerColumn` rows that scroll sideways
// (Home "Quick picks", charts, artist top songs). `shelf` is a shelf map (title, strapline,
// moreBrowseId, moreBrowseParams, tracks[]). Double-click / Enter plays the shelf from that song.
Column {
    id: root
    property var shelf: ({})
    /** Optional item model of the shelf's tracks (ShelfPageModel `items`): refreshes animate instead of rebuilding. */
    property var items: null
    property int rowsPerColumn: 4
    property real columnWidth: 380
    property bool numbered: false
    signal play(var tracks, int index)
    signal trackMenu(var track, real x, real y)
    signal artistClicked(string artistId)
    signal albumClicked(string albumId)
    signal moreClicked(string browseId, string browseParams)

    readonly property var tracks: shelf.tracks || []
    readonly property int columnCount: Math.ceil(tracks.length / rowsPerColumn)
    spacing: Theme.spacing.m
    width: parent ? parent.width : 800

    Item {
        width: root.width
        height: header.implicitHeight
        Column {
            id: header
            Text {
                textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
                visible: (root.shelf.strapline || "") !== ""
                text: (root.shelf.strapline || "").toUpperCase()
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.font.caption
                font.letterSpacing: 1
            }
            Text {
                textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
                text: root.shelf.title || ""
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.font.headline
                font.weight: Font.Bold
            }
        }
        Row {
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            spacing: Theme.spacing.xs
            Button {
                visible: (root.shelf.moreBrowseId || "") !== ""
                variant: "tonal"
                text: qsTr("See all")
                onClicked: root.moreClicked(root.shelf.moreBrowseId, root.shelf.moreBrowseParams || "")
            }
            IconButton {
                focusPolicy: Qt.NoFocus // keyboard users reach every row with Tab and the arrows (9.8)
                visible: root.columnCount * (root.columnWidth + Theme.spacing.l) > root.width
                iconName: "chevron-left"
                toolTip: qsTr("Scroll left")
                enabled: !list.atXBeginning
                onClicked: list.flick(2400, 0)
            }
            IconButton {
                focusPolicy: Qt.NoFocus // keyboard users reach every row with Tab and the arrows (9.8)
                visible: root.columnCount * (root.columnWidth + Theme.spacing.l) > root.width
                iconName: "chevron-right"
                toolTip: qsTr("Scroll right")
                enabled: !list.atXEnd
                onClicked: list.flick(-2400, 0)
            }
        }
    }

    // Columns of `rowsPerColumn` rows, filled top to bottom and scrolled sideways: a GridView,
    // so a refresh moves, adds and removes single songs (ADR-0180) instead of rebuilding columns.
    GridView {
        id: list
        width: root.width
        height: Math.min(root.rowsPerColumn, root.tracks.length) * 56
        flow: GridView.FlowTopToBottom
        cellHeight: 56
        // One column fills the width when everything fits in it.
        cellWidth: root.columnCount === 1 ? root.width : root.columnWidth + Theme.spacing.l
        clip: true
        // A single column has nothing to scroll; leave the wheel to the page.
        interactive: root.columnCount > 1
        boundsBehavior: Flickable.StopAtBounds
        model: root.items !== null ? root.items : root.tracks
        add: Transition {
            NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.list; easing.type: Easing.OutCubic }
            NumberAnimation { property: "scale"; from: 0.96; to: 1; duration: Theme.motion.list; easing.type: Easing.OutCubic }
        }
        remove: Transition {
            NumberAnimation { property: "opacity"; to: 0; duration: Theme.motion.list }
        }
        displaced: Transition {
            NumberAnimation { properties: "x,y"; duration: Theme.motion.list; easing.type: Easing.OutCubic }
            NumberAnimation { properties: "opacity,scale"; to: 1; duration: Theme.motion.list }
        }
        move: Transition {
            NumberAnimation { properties: "x,y"; duration: Theme.motion.list; easing.type: Easing.OutCubic }
            NumberAnimation { properties: "opacity,scale"; to: 1; duration: Theme.motion.list }
        }
        delegate: TrackRow {
            id: song
            required property var model
            required property int index
            readonly property var entry: song.model.entry !== undefined ? song.model.entry : song.model.modelData
            width: root.columnCount === 1 ? root.width : root.columnWidth
            track: song.entry
            number: root.numbered ? song.index + 1 : -1
            showAlbum: root.columnCount === 1
            current: PlayerBridge.videoId !== "" && PlayerBridge.videoId === song.entry.videoId
            onPlay: root.play(root.tracks, song.index)
            onMenuRequested: (x, y) => root.trackMenu(song.entry, x, y)
            onArtistClicked: (id) => root.artistClicked(id)
            onAlbumClicked: (id) => root.albumClicked(id)
        }
    }
}
