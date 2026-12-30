import QtQuick
import YtmDesktop

// Shelf pages pushed from Home and Search (14.6.2, ADR-0304): a mood or genre, "Moods & genres",
// New releases, a shelf's "More", and Charts with its country picker (a sheet). The same
// ShelfPageModel / ChartsPageModel as the desktop's ShelfPage and ChartsPage, drawn by
// MShelvesView: cached first, pull to refresh, more shelves on scroll.
MPage {
    id: page
    readonly property var props: route.props || {}
    readonly property bool charts: route.page === "charts"
    readonly property var source: charts ? chartsModel : browseModel
    title: props.title || (charts ? qsTr("Charts") : browseModel.title)
    flickable: shelves.list
    property var a11yActions: shelves.a11yActions
    readonly property alias view: shelves
    readonly property alias countrySheet: countries

    ShelfPageModel {
        id: browseModel
        browseParams: page.charts ? "" : (page.props.browseParams || "")
        browseId: page.charts ? "" : (page.props.browseId || "")
    }
    ChartsPageModel {
        id: chartsModel
        country: page.charts ? (page.props.country || "") : ""
    }

    Accessible.role: Accessible.Pane
    Accessible.name: title

    MShelvesView {
        id: shelves
        objectName: "browseShelves"
        anchors.fill: parent
        source: page.source
        idle: !page.charts && (page.props.browseId || "") === ""
        sideMargin: page.sideMargin
        sizeClass: page.sizeClass
        bottomClearance: page.bottomClearance
        lead: page.charts ? countryRow : null
        onOpenCard: card => page.openCard(card)
        onPlayTracks: (tracks, index, context) => page.playRequested(tracks, index, context)
        onMenu: (item, anchor) => page.menuRequested(item, anchor)
        onMoreClicked: (id, params, title) => {
            if (!page.nav.openMore(id, params, title))
                page.toast(qsTr("Nothing to open here yet"), "", null)
        }
    }

    // --- Charts: the country picker ---
    Component {
        id: countryRow
        Item {
            height: countryChip.implicitHeight
            MChip {
                id: countryChip
                objectName: "chartsCountry"
                x: page.sideMargin
                iconName: "chevron-down"
                enabled: chartsModel.countries.length > 0
                text: chartsModel.countryName !== "" ? chartsModel.countryName : qsTr("Choose a country")
                Accessible.name: qsTr("Country: %1").arg(text)
                Accessible.description: qsTr("Opens the list of countries")
                onClicked: countries.open(countryChip)
            }
        }
    }
    MBottomSheet {
        id: countries
        objectName: "countrySheet"
        // Sheets cover the whole window (the shell's overlay layer), not just the page.
        parent: page.Window.window ? page.Window.window.contentItem : page
        anchors.fill: parent
        z: 120
        title: qsTr("Charts for")
        topInset: MobilePlatform.insetTop
        bottomInset: MobilePlatform.insetBottom
        fillsHeight: chartsModel.countries.length > 6
        MText {
            x: MTokens.space.l
            width: parent.width - 2 * MTokens.space.l
            height: Math.max(MTokens.touchTarget, implicitHeight)
            role: "title"
            text: countries.title
            Accessible.role: Accessible.Heading
            Accessible.name: text
            Accessible.ignored: false
        }
        Repeater {
            model: countries.opened ? chartsModel.countries : []
            delegate: MListRow {
                required property var modelData
                width: parent ? parent.width : 0
                size: "oneLine"
                leading: modelData.code === chartsModel.country ? "icon" : "none"
                leftPadding: modelData.code === chartsModel.country ? MTokens.space.l : MTokens.space.l + MTokens.icon + MTokens.space.l
                iconName: "check"
                title: modelData.name
                showMore: false
                Accessible.role: Accessible.RadioButton
                Accessible.checkable: true
                Accessible.checked: modelData.code === chartsModel.country
                onClicked: {
                    chartsModel.country = modelData.code // before dismiss(): closing destroys this row
                    countries.dismiss()
                }
            }
        }
    }
}
