import QtQuick
import YtmDesktop

// Shelves page: Home, Explore, Charts, mood/"More" pages (browseId + browseParams) and search
// results (query). More shelves load as you scroll (ShelfPageModel continuations, 7.4).
// Shelf layouts: song shelves → TrackShelf columns (Quick picks), mood buttons → MoodTile
// grid, a lone big shelf ("See all" pages, new releases) → a wrapped card grid, anything else
// → ShelfCarousel. `lead` puts page-specific content (Explore tiles, the charts country
// picker) above the shelves; `source` swaps in another model (ChartsPageModel).
ListView {
    id: page
    required property var router
    property string browseId: ""
    property string browseParams: ""
    property string query: ""
    property string heading: ""
    /** Home: chips filter this page in place (moods like "Relax") instead of opening a page. */
    property bool chipsFilterInPlace: false
    /** Optional content between the heading and the shelves. */
    property Component lead: null
    /** The shelves model; a ChartsPageModel on the charts page. */
    property ShelfPageModel source: defaultModel
    property string selectedChip: ""
    signal cardMenu(var card, real x, real y)
    signal trackMenu(var track, real x, real y)
    signal toast(string text)

    readonly property ShelfPageModel defaultModel: ShelfPageModel {
        browseParams: page.browseParams
        browseId: page.query === "" ? page.browseId : ""
        Component.onCompleted: if (page.query !== "") search(page.query)
    }

    clip: true
    spacing: Theme.spacing.xxl
    boundsBehavior: Flickable.StopAtBounds
    leftMargin: Theme.spacing.xl
    rightMargin: Theme.spacing.xl
    topMargin: Theme.spacing.l
    bottomMargin: Theme.spacing.xxl
    reuseItems: true
    model: source

    // Stale-while-revalidate (ADR-0182): the page opens from its cached copy and a background
    // refresh arrives as a diff. Shelves that appear fade and grow in, gone ones fade out and the
    // rest slide to their new places; inside a shelf the carousel does the same with its cards.
    // Every duration is a Theme.motion token: with animation off the change is instant. Items
    // above the viewport change without moving what is on screen (ListView keeps the visible items).
    add: Transition {
        objectName: "shelfAdd"
        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.list; easing.type: Easing.OutCubic }
        NumberAnimation { property: "scale"; from: 0.98; to: 1; duration: Theme.motion.list; easing.type: Easing.OutCubic }
    }
    remove: Transition {
        objectName: "shelfRemove"
        NumberAnimation { property: "opacity"; to: 0; duration: Theme.motion.list }
        NumberAnimation { property: "scale"; to: 0.98; duration: Theme.motion.list }
    }
    displaced: Transition {
        objectName: "shelfDisplaced"
        NumberAnimation { property: "y"; duration: Theme.motion.list; easing.type: Easing.OutCubic }
        NumberAnimation { properties: "opacity,scale"; to: 1; duration: Theme.motion.list }
    }
    move: Transition {
        objectName: "shelfMove"
        NumberAnimation { property: "y"; duration: Theme.motion.list; easing.type: Easing.OutCubic }
        NumberAnimation { properties: "opacity,scale"; to: 1; duration: Theme.motion.list }
    }

    // Back to a page: it opens where it was left (the model keeps the position for the session).
    property bool scrollRestored: false
    Timer {
        id: restoreScroll
        interval: 0
        onTriggered: {
            page.scrollRestored = true
            if (page.router && page.router.direction === -1 && page.source.savedScroll > 0)
                page.contentY = page.source.savedScroll
        }
    }
    onCountChanged: if (!page.scrollRestored && page.count > 0) restoreScroll.restart()
    Component.onCompleted: if (page.count > 0) restoreScroll.restart()
    Component.onDestruction: page.source.saveScroll(page.contentY)

    // Continuations (7.4): ListView only calls fetchMore when the last delegate is created,
    // which is too late for a smooth scroll, so ask for the next page when the end is within a screen. A page that added nothing stops the automatic fetch
    // (no request loops); scrolling again retries.
    property int countAtLastFetch: -1
    function loadMoreIfNearEnd() {
        if (page.source.loading || page.count === 0)
            return
        if (page.contentHeight - page.contentY - page.height > page.height)
            return
        if (page.count === page.countAtLastFetch && !page.moving)
            return
        page.countAtLastFetch = page.count
        page.source.fetchMore(page.source.index(-1, -1))
    }
    onContentYChanged: loadMoreIfNearEnd()
    onContentHeightChanged: moreCheck.restart()
    // Deferred check (the `Qt` global isn't usable in this compiled module, so no callLater).
    Timer { id: moreCheck; interval: 50; onTriggered: page.loadMoreIfNearEnd() }
    Connections {
        target: page.source
        function onLoadingChanged() { if (!page.source.loading) moreCheck.restart() }
    }

    function openCard(card) {
        if (card.videoId !== "" && (card.kind === "song" || card.kind === "video")) {
            EngineBridge.playTracks([{ videoId: card.videoId, title: card.title, thumbnail: card.thumbnail, artists: card.artists }], 0, card.title)
            return
        }
        if (!page.router.openCard(card))
            page.toast(qsTr("Nothing to open here yet"))
    }
    function selectChip(chip) {
        if (page.query !== "") {
            page.selectedChip = chip.label
            page.source.search(page.query, chip.params)
        } else if (page.chipsFilterInPlace) {
            // A second click on the selected chip clears the filter.
            const off = page.selectedChip === chip.label
            page.selectedChip = off ? "" : chip.label
            page.source.browseParams = off ? "" : chip.params
        } else {
            page.router.go("browse", { browseId: "FEmusic_moods_and_genres_category", browseParams: chip.params, title: chip.label })
        }
    }

    header: Column {
        width: page.width - page.leftMargin - page.rightMargin
        spacing: Theme.spacing.l
        bottomPadding: Theme.spacing.l
        Label {
            visible: text !== ""
            role: "display"
            text: page.heading !== "" ? page.heading : page.source.title
        }
        Flow {
            width: parent.width
            spacing: Theme.spacing.s
            visible: page.source.chips.length > 0
            Repeater {
                model: page.source.chips
                delegate: Chip {
                    required property var modelData
                    text: modelData.label
                    checked: page.selectedChip === modelData.label
                    onClicked: page.selectChip(modelData)
                }
            }
        }
        Loader {
            width: parent.width
            active: page.lead !== null
            sourceComponent: page.lead
        }
        // Top result for searches.
        Card {
            visible: page.query !== "" && page.source.topResult.title !== undefined
            card: page.source.topResult
            artSize: 160
            onOpened: (c) => page.openCard(c)
        }
        Column {
            visible: page.source.loading && page.source.count === 0
            spacing: Theme.spacing.m
            Skeleton { width: 260; height: 28 }
            Row {
                spacing: Theme.spacing.l
                Repeater { model: 5; delegate: Skeleton { width: 168; height: 168; radius: Theme.radius.m } }
            }
        }
        // 7.14: a failed load offers a retry (search mode re-runs the same query).
        ErrorState {
            visible: page.source.error !== "" && !page.source.loading
            detail: page.source.error
            onRetry: page.source.reload()
        }
    }

    delegate: Column {
        id: row
        required property var model
        required property int index
        readonly property var cards: row.model.cards || []
        readonly property var tracks: row.model.tracks || []
        readonly property bool moods: cards.length > 0 && cards.every((c) => c.kind === "mood")
        readonly property bool grid: !moods && page.query === "" && page.count === 1 && cards.length > 8
        width: page.width - page.leftMargin - page.rightMargin
        spacing: Theme.spacing.m
        // A Home chip loads another page: the shelves it replaces dim until the new ones slide in.
        opacity: page.source.replacing ? 0.5 : 1
        Behavior on opacity { NumberAnimation { duration: Theme.motion.normal } }

        ShelfCarousel {
            visible: row.cards.length > 0 && !row.moods && !row.grid
            width: row.width
            shelf: ({ title: row.model.title, strapline: row.model.strapline, moreBrowseId: row.model.moreBrowseId, cards: row.cards })
            items: visible ? (row.model.items || null) : null
            onCardOpened: (c) => page.openCard(c)
            onCardMenu: (c, x, y) => page.cardMenu(c, x, y)
            onMoreClicked: (id) => page.router.openMore(id, row.model.moreBrowseParams, row.model.title)
        }
        // Mood/genre buttons and "See all" grids wrap instead of scrolling sideways.
        Label {
            visible: (row.moods || row.grid) && text !== ""
            role: "headline"
            text: row.model.title || ""
        }
        Flow {
            visible: row.moods
            width: row.width
            spacing: Theme.spacing.m
            Repeater {
                model: row.moods ? row.cards : []
                delegate: MoodTile {
                    required property var modelData
                    width: Math.floor((row.width - Theme.spacing.m * 4) / 5)
                    card: modelData
                    onOpened: (c) => page.openCard(c)
                }
            }
        }
        Flow {
            visible: row.grid
            width: row.width
            spacing: Theme.spacing.l
            Repeater {
                model: row.grid ? row.cards : []
                delegate: Card {
                    required property var modelData
                    card: modelData
                    artSize: Math.floor((row.width - Theme.spacing.l * 5) / 6)
                    onOpened: (c) => page.openCard(c)
                    onMenuRequested: (c, x, y) => page.cardMenu(c, x, y)
                }
            }
        }
        // Song shelves (Quick picks, trending, charts): columns of rows that scroll sideways.
        TrackShelf {
            visible: row.cards.length === 0 && row.tracks.length > 0
            width: row.width
            shelf: row.model
            items: visible ? (row.model.items || null) : null
            rowsPerColumn: 4
            columnWidth: Math.max(340, Math.min(440, (row.width - Theme.spacing.l * 2) / 3))
            onPlay: (tracks, i) => EngineBridge.playTracks(tracks, i, row.model.title)
            onTrackMenu: (t, x, y) => page.trackMenu(t, x, y)
            onArtistClicked: (id) => page.router.go("artist", { channelId: id })
            onAlbumClicked: (id) => page.router.go("album", { browseId: id })
            onMoreClicked: (id, params) => page.router.openMore(id, params, row.model.title)
        }
    }

    footer: Item {
        width: page.width
        height: page.source.loadingMore && page.source.count > 0 ? 80 : 0 // a background refresh shows nothing
        Skeleton { anchors.centerIn: parent; width: 220; height: 20; visible: parent.height > 0 }
    }
}
