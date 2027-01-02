import QtQuick
import YtmDesktop

// "Quick picks" and every other song shelf on a phone (14.6.1, ADR-0301): song rows in columns
// of `rowsPerPage`, paged sideways. A column is the screen width minus a peek of the next one,
// so it is plain that there is more; a swipe snaps to the next column. Rows are the shared
// MListRow (64 dp, ⋮ always shown, long-press the same), and each column is one TalkBack list.
// Without gestures: TalkBack's scroll actions and the "Next page" / "Previous page" a11yActions.
ListView {
    id: view
    /** Track maps (Convert::ToVariant(Track)). */
    property var tracks: []
    property int rowsPerPage: 4
    property real sideMargin: 16
    /** How much of the next column shows at the trailing edge. */
    property real peek: 40
    /** The shelf's title, for the play context ("Quick picks") and names. */
    property string title: ""
    /** Row tapped: play the shelf from that song. */
    signal play(int index)
    signal trackMenu(var track, Item anchor)

    readonly property int pageCount: Math.ceil(tracks.length / Math.max(1, rowsPerPage))
    /** On wide windows several columns show side by side. */
    property real maxColumnWidth: 440
    readonly property real columnWidth: Math.min(maxColumnWidth, pageCount > 1 ? Math.max(240, width - sideMargin - peek - spacing) : width - 2 * sideMargin)
    property var a11yActions: [
        { name: qsTr("Next page"), run: () => view.goToPage(view.currentPage + 1) },
        { name: qsTr("Previous page"), run: () => view.goToPage(view.currentPage - 1) }
    ]
    readonly property int currentPage: Math.max(0, Math.min(pageCount - 1, Math.round((contentX - originX + leftMargin) / Math.max(1, columnWidth + spacing))))

    function goToPage(i) {
        const target = Math.max(0, Math.min(pageCount - 1, i))
        positionViewAtIndex(target, ListView.Beginning)
    }
    /** The track at `index` as the shared row wants it. */
    function artistsText(t) {
        return t.artistsText || (t.artists || []).map(a => a.name).join(", ")
    }

    orientation: ListView.Horizontal
    implicitHeight: contentItem.childrenRect.height
    height: implicitHeight
    leftMargin: sideMargin
    rightMargin: sideMargin
    spacing: MTokens.space.s
    snapMode: ListView.SnapToItem
    preferredHighlightBegin: 0
    boundsBehavior: Flickable.StopAtBounds
    flickDeceleration: 4000
    clip: false
    model: pageCount
    Accessible.role: Accessible.List
    Accessible.name: title

    delegate: Column {
        id: column
        required property int index
        width: view.columnWidth
        Accessible.role: Accessible.List
        Accessible.name: qsTr("%1, page %2 of %3").arg(view.title).arg(index + 1).arg(view.pageCount)
        Repeater {
            model: view.tracks.slice(column.index * view.rowsPerPage, (column.index + 1) * view.rowsPerPage)
            delegate: MListRow {
                required property var modelData
                required property int index
                readonly property int trackIndex: column.index * view.rowsPerPage + index
                width: column.width
                size: "song"
                leftPadding: 0
                kindLabel: qsTr("Song")
                title: modelData.title || ""
                subtitle: view.artistsText(modelData) + (modelData.albumName ? " \u2022 " + modelData.albumName : "")
                artworkUrl: modelData.thumbnail || ""
                artworkTint: MTokens.tintFor(modelData.videoId || modelData.title || "")
                dimmed: modelData.available === false
                trackId: modelData.videoId || ""
                onActivated: view.play(trackIndex)
                onMoreRequested: anchor => view.trackMenu(modelData, anchor)
            }
        }
    }
}
