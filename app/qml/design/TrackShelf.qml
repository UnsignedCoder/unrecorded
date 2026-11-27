import QtQuick
import YtmDesktop

// A titled shelf of songs laid out as columns of `rowsPerColumn` rows that scroll sideways
// (Home "Quick picks", charts, artist top songs). `shelf` is a shelf map (title, strapline,
// moreBrowseId, moreBrowseParams, tracks[]). Double-click / Enter plays the shelf from that song.
Column {
    id: root
    property var shelf: ({})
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

    ListView {
        id: list
        width: root.width
        height: Math.min(root.rowsPerColumn, root.tracks.length) * 56
        orientation: ListView.Horizontal
        spacing: Theme.spacing.l
        clip: true
        // A single column has nothing to scroll; leave the wheel to the page.
        interactive: root.columnCount > 1
        boundsBehavior: Flickable.StopAtBounds
        // One column fills the width when everything fits in it.
        model: root.columnCount
        delegate: Column {
            id: column
            required property int index
            width: root.columnCount === 1 ? root.width : root.columnWidth
            Repeater {
                model: root.tracks.slice(column.index * root.rowsPerColumn, (column.index + 1) * root.rowsPerColumn)
                delegate: TrackRow {
                    required property var modelData
                    required property int index
                    readonly property int position: column.index * root.rowsPerColumn + index
                    width: column.width
                    track: modelData
                    number: root.numbered ? position + 1 : -1
                    showAlbum: root.columnCount === 1
                    current: PlayerBridge.videoId !== "" && PlayerBridge.videoId === modelData.videoId
                    onPlay: root.play(root.tracks, position)
                    onMenuRequested: (x, y) => root.trackMenu(modelData, x, y)
                    onArtistClicked: (id) => root.artistClicked(id)
                    onAlbumClicked: (id) => root.albumClicked(id)
                }
            }
        }
    }
}
