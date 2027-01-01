import QtQuick
import YtmDesktop

// "See all" on a phone (14.6.4): a browse page (an artist's albums or singles, a shelf's full
// list) as a grid of cards, sized so two or more fit across, or as song rows. A page with
// several shelves heads each one. It is the phone's "browse" route, so any "More" that isn't a
// playlist, album or artist lands here (Router.openMore).
//
// Data: ShelfPageModel (cached-first). With the preview's fixtures, a stand-in (ADR-0305).
MPage {
    id: page
    readonly property var props: route.props || {}
    readonly property var fixtures: demo ? demo.library || null : null
    property var fake: null
    readonly property var src: fake ? fake : real

    title: props.title || src.title || ""
    flickable: list

    onReadyChanged: attach()
    onDemoChanged: attach()
    function attach() {
        if (!ready || fake || !fixtures)
            return
        fake = fixtures.makeShelves(page, props.browseId || "", props.browseParams || "", props.title || "")
    }

    ShelfPageModel {
        id: real
        browseParams: page.ready && !page.fixtures ? page.props.browseParams || "" : ""
        browseId: page.ready && !page.fixtures ? page.props.browseId || "" : ""
    }

    function playTracks(tracks, index, title) {
        if (fixtures)
            fixtures.playTracks(tracks, index, title)
        else
            EngineBridge.playTracks(tracks, index, title)
    }
    function openCard(card) {
        if ((card.kind === "song" || card.kind === "video") && card.videoId) {
            playTracks([{ videoId: card.videoId, title: card.title, thumbnail: card.thumbnail || "", artists: card.artists || [],
                          artistsText: (card.artists || []).map(a => a.name).join(", ") }], 0, card.title)
            return
        }
        nav.openCard(card)
    }

    /** Grid geometry: as many 152 dp cards as fit (at least two), stretched to fill the row. */
    readonly property real gap: MTokens.space.m
    readonly property int columns: Math.max(2, Math.floor((width - 2 * sideMargin + gap) / (MTokens.cardArtwork + gap)))
    readonly property real cardSize: Math.floor((width - 2 * sideMargin - (columns - 1) * gap) / columns)

    ListView {
        id: list
        objectName: "seeAllList"
        anchors.fill: parent
        bottomMargin: page.bottomClearance
        model: page.src
        spacing: MTokens.space.l
        Accessible.role: Accessible.List
        Accessible.name: page.title

        header: Column {
            width: list.width
            MSkeletonRows {
                width: parent.width
                visible: page.src.loading && page.src.count === 0
                size: "twoLine"
                count: 6
                sideMargin: page.sideMargin
            }
            MEmptyState {
                objectName: "seeAllError"
                width: parent.width
                visible: !page.src.loading && page.src.count === 0 && (page.src.error || "") !== ""
                error: true
                iconName: "warning"
                title: qsTr("Couldn't load this")
                body: page.src.error || ""
                actionText: qsTr("Retry")
                onActionClicked: page.src.reload()
            }
        }

        delegate: Column {
            id: shelf
            required property int index
            required property var model
            readonly property var cards: model.cards || []
            readonly property var tracks: model.tracks || []
            readonly property string shelfTitle: model.title || ""
            width: list.width
            spacing: MTokens.space.s
            MText {
                x: page.sideMargin
                width: parent.width - 2 * page.sideMargin
                // One shelf is the page itself: its title is already in the top app bar.
                visible: page.src.count > 1 && text !== ""
                role: "title"
                text: shelf.shelfTitle
                wrapMode: Text.Wrap
                Accessible.role: Accessible.Heading
                Accessible.name: text
                Accessible.ignored: false
            }
            Flow {
                objectName: "seeAllGrid"
                x: page.sideMargin
                width: parent.width - 2 * page.sideMargin
                visible: shelf.cards.length > 0
                spacing: page.gap
                Accessible.role: Accessible.List
                Accessible.name: shelf.shelfTitle
                Repeater {
                    model: shelf.cards
                    delegate: MCard {
                        required property var modelData
                        artSize: page.cardSize
                        title: modelData.title || ""
                        subtitle: [modelData.subtitle || "", modelData.year || ""].filter(s => s !== "").join(" • ")
                        artworkUrl: modelData.thumbnail || ""
                        artworkTint: modelData.tint || Theme.surfaceRaised
                        round: modelData.kind === "artist"
                        kindLabel: modelData.kind === "artist" ? qsTr("Artist") : modelData.kind === "album" ? qsTr("Album")
                                 : modelData.kind === "single" ? qsTr("Single") : modelData.kind === "playlist" ? qsTr("Playlist") : ""
                        onClicked: page.openCard(modelData)
                        onMoreRequested: anchor => page.menuRequested(modelData, anchor)
                    }
                }
            }
            Repeater {
                model: shelf.cards.length === 0 ? shelf.tracks : []
                delegate: MListRow {
                    required property var modelData
                    required property int index
                    width: list.width
                    size: "song"
                    kindLabel: qsTr("Song")
                    title: modelData.title || ""
                    subtitle: modelData.artistsText || ""
                    artworkUrl: modelData.thumbnail || ""
                    artworkTint: modelData.tint || Theme.surfaceRaised
                    trailingText: modelData.durationLabel || ""
                    trackId: modelData.videoId || ""
                    onActivated: page.playTracks(shelf.tracks, index, shelf.shelfTitle)
                    onMoreRequested: anchor => page.menuRequested(modelData, anchor)
                }
            }
        }
    }

    MPullToRefresh {
        id: refresher
        target: list
        onRefreshRequested: page.src.reload()
    }
    Timer {
        interval: 400
        repeat: true
        running: refresher.refreshing
        onTriggered: if (!page.src.loading) refresher.refreshing = false
    }
}
