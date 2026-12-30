import QtQuick
import YtmDesktop

// Search (14.5.2 placeholder; the real page is 14.6.2). ADR-0262: Explore lives here, under
// the field, so the bar has three destinations. Recent searches, then Explore's entry points
// and the mood grid.
MPage {
    id: page
    title: qsTr("Search")
    flickable: list

    Flickable {
        id: list
        objectName: "searchList"
        anchors.fill: parent
        contentWidth: width
        contentHeight: column.height + page.bottomClearance
        boundsBehavior: Flickable.StopAtBounds
        Column {
            id: column
            width: list.width
            topPadding: MTokens.space.s
            spacing: MTokens.space.l
            MSearchField {
                id: field
                x: page.sideMargin
                width: parent.width - 2 * page.sideMargin
                onAccepted: text => {
                    if (text.trim() !== "")
                        page.nav.go("results", { title: qsTr("Results for \u201c%1\u201d").arg(text.trim()), query: text.trim() })
                }
            }
            Column {
                width: parent.width
                visible: page.demo !== null
                MText {
                    x: page.sideMargin
                    height: Math.max(MTokens.touchTarget, implicitHeight)
                    role: "titleSmall"
                    text: qsTr("Recent searches")
                    Accessible.role: Accessible.Heading
                    Accessible.name: text
                    Accessible.ignored: false
                }
                Repeater {
                    model: page.demo ? page.demo.recentSearches : []
                    delegate: MListRow {
                        required property string modelData
                        width: column.width
                        size: "oneLine"
                        iconName: "history"
                        title: modelData
                        showMore: false
                        onClicked: page.nav.go("results", { title: qsTr("Results for \u201c%1\u201d").arg(modelData), query: modelData })
                    }
                }
            }
            MText {
                x: page.sideMargin
                width: parent.width - 2 * page.sideMargin
                role: "title"
                text: qsTr("Explore")
                Accessible.role: Accessible.Heading
                Accessible.name: text
                Accessible.ignored: false
            }
            Flow {
                x: page.sideMargin
                width: parent.width - 2 * page.sideMargin
                spacing: MTokens.space.s
                MChip { text: qsTr("New releases"); iconName: "album"; onClicked: page.nav.go("browse", { title: text }) }
                MChip { text: qsTr("Charts"); iconName: "explore"; onClicked: page.nav.go("charts", { title: text }) }
                MChip { text: qsTr("Moods & genres"); iconName: "radio"; onClicked: page.nav.go("browse", { title: text }) }
            }
            Grid {
                id: moods
                x: page.sideMargin
                width: parent.width - 2 * page.sideMargin
                columns: page.sizeClass === "compact" ? 2 : 4
                spacing: MTokens.space.s
                readonly property real cellWidth: (width - (columns - 1) * spacing) / columns
                Repeater {
                    model: page.demo ? page.demo.moods : []
                    delegate: MMoodTile {
                        required property string modelData
                        required property int index
                        width: moods.cellWidth
                        text: modelData
                        stripe: ["#b0485a", "#2f6f8f", "#9a5a2f", "#3d7a4f", "#7a4b9e"][index % 5]
                        onClicked: page.nav.go("browse", { title: modelData })
                    }
                }
            }
        }
    }
}
