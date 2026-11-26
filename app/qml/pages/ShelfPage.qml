import QtQuick
import YtmDesktop

// Shelves page: Home, Explore, mood/"More" pages (browseId + browseParams) and search
// results (query). More shelves load as you scroll (ShelfPageModel continuations).
ListView {
    id: page
    required property var router
    property string browseId: ""
    property string browseParams: ""
    property string query: ""
    property string heading: ""
    signal cardMenu(var card, real x, real y)
    signal trackMenu(var track, real x, real y)
    signal toast(string text)

    clip: true
    spacing: Theme.spacing.xxl
    boundsBehavior: Flickable.StopAtBounds
    leftMargin: Theme.spacing.xl
    rightMargin: Theme.spacing.xl
    topMargin: Theme.spacing.l
    bottomMargin: Theme.spacing.xxl
    reuseItems: true
    model: ShelfPageModel {
        id: shelves
        browseParams: page.browseParams
        browseId: page.query === "" ? page.browseId : ""
        Component.onCompleted: if (page.query !== "") search(page.query)
    }

    function openCard(card) {
        if (card.videoId !== "" && (card.kind === "song" || card.kind === "video")) {
            EngineBridge.playTracks([{ videoId: card.videoId, title: card.title, thumbnail: card.thumbnail, artists: card.artists }], 0, card.title)
            return
        }
        if (!page.router.openCard(card))
            page.toast(qsTr("Nothing to open here yet"))
    }

    header: Column {
        width: page.width - page.leftMargin - page.rightMargin
        spacing: Theme.spacing.l
        bottomPadding: Theme.spacing.l
        Label {
            visible: text !== ""
            role: "display"
            text: page.heading !== "" ? page.heading : shelves.title
        }
        Flow {
            width: parent.width
            spacing: Theme.spacing.s
            visible: shelves.chips.length > 0
            Repeater {
                model: shelves.chips
                delegate: Chip {
                    required property var modelData
                    text: modelData.label
                    checked: false
                    onClicked: page.query !== "" ? shelves.search(page.query, modelData.params)
                                                 : page.router.go("browse", { browseId: "FEmusic_moods_and_genres_category", browseParams: modelData.params, title: modelData.label })
                }
            }
        }
        // Top result for searches.
        Card {
            visible: page.query !== "" && shelves.topResult.title !== undefined
            card: shelves.topResult
            artSize: 160
            onOpened: (c) => page.openCard(c)
        }
        Column {
            visible: shelves.loading && shelves.count === 0
            spacing: Theme.spacing.m
            Skeleton { width: 260; height: 28 }
            Row {
                spacing: Theme.spacing.l
                Repeater { model: 5; delegate: Skeleton { width: 168; height: 168; radius: Theme.radius.m } }
            }
        }
        // 7.14: a failed load offers a retry (search mode re-runs the same query).
        ErrorState {
            visible: shelves.error !== "" && !shelves.loading
            detail: shelves.error
            onRetry: shelves.reload()
        }
    }

    delegate: Column {
        id: shelf
        required property var model
        required property int index
        width: page.width - page.leftMargin - page.rightMargin
        spacing: Theme.spacing.m

        ShelfCarousel {
            visible: (shelf.model.cards || []).length > 0
            width: shelf.width
            shelf: ({ title: shelf.model.title, strapline: shelf.model.strapline, moreBrowseId: shelf.model.moreBrowseId, cards: shelf.model.cards })
            onCardOpened: (c) => page.openCard(c)
            onCardMenu: (c, x, y) => page.cardMenu(c, x, y)
            onMoreClicked: (id) => page.router.go("browse", { browseId: id, title: shelf.model.title })
        }
        Label {
            visible: (shelf.model.cards || []).length === 0 && (shelf.model.tracks || []).length > 0
            role: "headline"
            text: shelf.model.title
        }
        // Track shelves (Quick picks, Trending...): two columns of rows on wide windows.
        Grid {
            visible: (shelf.model.tracks || []).length > 0
            columns: shelf.width > 1100 ? 2 : 1
            columnSpacing: Theme.spacing.xl
            Repeater {
                model: (shelf.model.tracks || []).slice(0, 8)
                delegate: TrackRow {
                    required property var modelData
                    required property int index
                    width: (shelf.width - (shelf.width > 1100 ? Theme.spacing.xl : 0)) / (shelf.width > 1100 ? 2 : 1)
                    track: modelData
                    showAlbum: false
                    current: PlayerBridge.hasTrack && PlayerBridge.track.videoId === modelData.videoId
                    onPlay: EngineBridge.playTracks(shelf.model.tracks, index, shelf.model.title)
                    onMenuRequested: (x, y) => page.trackMenu(modelData, x, y)
                    onArtistClicked: (id) => page.router.go("artist", { channelId: id })
                    onAlbumClicked: (id) => page.router.go("album", { browseId: id })
                }
            }
        }
    }

    footer: Item {
        width: page.width
        height: shelves.loading && shelves.count > 0 ? 80 : 0
        Skeleton { anchors.centerIn: parent; width: 220; height: 20; visible: parent.height > 0 }
    }
}
