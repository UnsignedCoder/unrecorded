import QtQuick
import YtmDesktop

// Home (14.5.2 placeholder; the real page is 14.6.1): mood chips, Quick picks as song rows and
// shelves of cards, with pull to refresh. It shows the shell's structure with made-up content
// (MDemoContent) until the engine-backed shelves arrive.
MPage {
    id: page
    title: qsTr("Home")
    flickable: list

    Flickable {
        id: list
        objectName: "homeList"
        anchors.fill: parent
        contentWidth: width
        contentHeight: column.height + page.bottomClearance
        Accessible.role: Accessible.List
        Accessible.name: page.title
        Column {
            id: column
            width: list.width
            topPadding: MTokens.space.s
            spacing: MTokens.space.xl

            ListView {
                id: moods
                width: parent.width
                height: MTokens.touchTarget * Math.max(1, Math.ceil(MTokens.fontScale))
                orientation: ListView.Horizontal
                leftMargin: page.sideMargin
                rightMargin: page.sideMargin
                spacing: MTokens.space.s
                boundsBehavior: Flickable.StopAtBounds
                model: page.demo ? page.demo.moods : []
                Accessible.role: Accessible.List
                Accessible.name: qsTr("Moods")
                delegate: MChip {
                    required property string modelData
                    anchors.verticalCenter: parent ? parent.verticalCenter : undefined
                    text: modelData
                    onClicked: page.nav.go("browse", { title: modelData })
                }
            }
            Column {
                width: parent.width
                MText {
                    x: page.sideMargin
                    width: parent.width - 2 * page.sideMargin
                    height: Math.max(MTokens.touchTarget, implicitHeight)
                    role: "title"
                    text: qsTr("Quick picks")
                    Accessible.role: Accessible.Heading
                    Accessible.name: text
                    Accessible.ignored: false
                }
                Repeater {
                    model: page.demo ? page.demo.quickPicks : []
                    delegate: MListRow {
                        required property var modelData
                        width: column.width
                        size: "song"
                        kindLabel: qsTr("Song")
                        title: modelData.title
                        subtitle: modelData.artistsText
                        trailingText: modelData.durationLabel
                        artworkTint: modelData.tint
                        onClicked: page.toast(qsTr("Playing %1").arg(modelData.title), "", null)
                        onMoreRequested: anchor => page.menuRequested(modelData, anchor)
                    }
                }
            }
            Repeater {
                model: page.demo ? page.demo.shelves : []
                delegate: MShelf {
                    required property var modelData
                    width: column.width
                    sideMargin: page.sideMargin
                    title: modelData.title
                    items: modelData.items
                    round: modelData.kind === "artist"
                    onMoreClicked: page.nav.go("browse", { title: modelData.title })
                    onCardClicked: card => page.nav.go(modelData.kind === "artist" ? "artist" : modelData.kind, { title: card.title, subtitle: card.subtitle, tint: card.tint })
                    onCardMenu: (card, anchor) => page.menuRequested(Object.assign({ kind: modelData.kind }, card), anchor)
                }
            }
        }
    }
    MPullToRefresh {
        id: refresher
        target: list
        onRefreshRequested: refreshDone.restart()
    }
    // The demo has nothing to fetch: the spinner shows briefly, then the page says so.
    Timer {
        id: refreshDone
        interval: 900
        onTriggered: {
            refresher.refreshing = false
            page.toast(qsTr("Home is up to date"), "", null)
        }
    }
}
