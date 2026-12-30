import QtQuick
import YtmDesktop

// Home (14.6.1, ADR-0301): YouTube Music's home page through the same ShelfPageModel as the
// desktop. Mood chips across the top filter the page in place (a second tap clears the filter),
// then the shelves: Quick picks and other song shelves as paged columns of rows, everything else
// as card carousels. Cached first: the last copy shows at once and a stale one refreshes in the
// background as a diff; pull down (or TalkBack's Refresh action) fetches it again now. More
// shelves load as you near the end.
MPage {
    id: page
    title: qsTr("Home")
    flickable: shelves.list

    /** The selected mood chip's label ("" = none). */
    property string selectedChip: ""
    readonly property alias source: home
    readonly property alias view: shelves
    property var a11yActions: shelves.a11yActions

    ShelfPageModel {
        id: home
        browseId: "FEmusic_home"
    }
    function selectChip(chip) {
        const off = selectedChip === chip.label
        selectedChip = off ? "" : chip.label
        home.browseParams = off ? "" : chip.params
        shelves.list.positionViewAtBeginning()
    }

    Accessible.role: Accessible.Pane
    Accessible.name: title

    MShelvesView {
        id: shelves
        objectName: "homeShelves"
        anchors.fill: parent
        source: home
        sideMargin: page.sideMargin
        sizeClass: page.sizeClass
        bottomClearance: page.bottomClearance
        lead: home.chips.length > 0 ? chipRow : null
        onOpenCard: card => page.openCard(card)
        onPlayTracks: (tracks, index, context) => page.playRequested(tracks, index, context)
        onMenu: (item, anchor) => page.menuRequested(item, anchor)
        onMoreClicked: (id, params, title) => {
            if (!page.nav.openMore(id, params, title))
                page.toast(qsTr("Nothing to open here yet"), "", null)
        }
    }
    Component {
        id: chipRow
        ListView {
            id: chips
            objectName: "homeChips"
            /** The tallest chip so far (a binding to the content's height would loop). */
            property real tallest: 0
            height: tallest
            orientation: ListView.Horizontal
            leftMargin: page.sideMargin
            rightMargin: page.sideMargin
            spacing: MTokens.space.s
            boundsBehavior: Flickable.StopAtBounds
            model: home.chips
            Accessible.role: Accessible.List
            Accessible.name: qsTr("Moods")
            delegate: MChip {
                required property var modelData
                onHeightChanged: chips.tallest = Math.max(chips.tallest, height)
                Component.onCompleted: chips.tallest = Math.max(chips.tallest, height)
                checkable: true
                checked: page.selectedChip === modelData.label
                text: modelData.label
                Accessible.description: checked ? qsTr("Showing %1 on Home. Activate again to show everything.").arg(modelData.label) : ""
                onClicked: {
                    page.selectChip(modelData)
                    checked = Qt.binding(() => page.selectedChip === modelData.label) // the click toggled it
                }
            }
        }
    }
}
