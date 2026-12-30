import QtQuick
import YtmDesktop

// Library (14.5.2 placeholder; the real page is 14.6.3): filter chips (one at a time, tap
// again to clear) over the saved collection as rows. Made-up content until 14.6.
MPage {
    id: page
    title: qsTr("Library")
    flickable: list
    property string filter: ""
    readonly property var filters: [
        { key: "playlist", label: qsTr("Playlists") },
        { key: "album", label: qsTr("Albums") },
        { key: "artist", label: qsTr("Artists") },
        { key: "download", label: qsTr("Downloads") }
    ]
    readonly property var rows: {
        const all = page.demo ? page.demo.libraryRows : []
        if (filter === "")
            return all
        return all.filter(r => filter === "artist" ? r.round === true
                             : filter === "download" ? r.icon === "downloaded"
                             : filter === "album" ? r.subtitle.startsWith("Album")
                             : r.subtitle.indexOf("laylist") >= 0)
    }

    ListView {
        id: list
        objectName: "libraryList"
        anchors.fill: parent
        bottomMargin: page.bottomClearance
        model: page.rows
        Accessible.role: Accessible.List
        Accessible.name: page.title
        header: ListView {
            width: list.width
            height: MTokens.touchTarget * Math.max(1, Math.ceil(MTokens.fontScale)) + MTokens.space.s
            orientation: ListView.Horizontal
            leftMargin: page.sideMargin
            rightMargin: page.sideMargin
            spacing: MTokens.space.s
            boundsBehavior: Flickable.StopAtBounds
            model: page.filters
            Accessible.role: Accessible.List
            Accessible.name: qsTr("Filters")
            delegate: MChip {
                required property var modelData
                objectName: "libraryFilter_" + modelData.key
                anchors.verticalCenter: parent ? parent.verticalCenter : undefined
                text: modelData.label
                checkable: true
                checked: page.filter === modelData.key
                onClicked: page.filter = checked ? modelData.key : ""
            }
        }
        delegate: MListRow {
            required property var modelData
            width: list.width
            size: "twoLine"
            leading: modelData.round ? "avatar" : "artwork"
            title: modelData.title
            subtitle: modelData.subtitle
            artworkTint: modelData.tint
            onClicked: page.nav.go(modelData.round ? "artist" : "playlist", { title: modelData.title, subtitle: modelData.subtitle, tint: modelData.tint, yours: modelData.subtitle.indexOf("You") >= 0 })
            onMoreRequested: anchor => page.menuRequested(Object.assign({ kind: modelData.round ? "artist" : "playlist" }, modelData), anchor)
        }
    }
}
