import QtQuick
import YtmDesktop

// Search results (7.9): a scope toggle between YouTube Music (network search, filter chips from
// the engine's search params) and Your library (the engine's local SearchEngine, instant and
// offline). Results open their pages through the Router; songs and videos play.
Item {
    id: page
    required property var router
    property string query: ""
    /** "ytm" or "library". */
    property string scope: "ytm"
    signal cardMenu(var card, real x, real y)
    signal trackMenu(var track, real x, real y)
    signal toast(string text)

    /** Label of the selected filter chip ("" = all results). */
    property string activeChip: ""

    function openCard(card) {
        if (card.videoId && card.videoId !== "" && (card.kind === "song" || card.kind === "video" || card.kind === "episode")) {
            EngineBridge.playTracks([{ videoId: card.videoId, title: card.title, thumbnail: card.thumbnail, artists: card.artists || [] }], 0, card.title)
            return
        }
        if (!page.router.openCard(card))
            page.toast(qsTr("Nothing to open here yet"))
    }
    function filterBy(label, params) {
        page.activeChip = label
        results.positionViewAtBeginning()
        shelves.search(page.query, params)
    }

    ShelfPageModel { id: shelves }
    // Network search only when that scope is showing (switching to it the first time runs it).
    property bool searchedYtm: false
    function ensureYtm() {
        if (page.scope === "ytm" && !page.searchedYtm && page.query !== "") {
            page.searchedYtm = true
            shelves.search(page.query)
        }
    }
    onScopeChanged: ensureYtm()
    Component.onCompleted: ensureYtm()

    // An unknown section is empty: nothing is built until the library scope is showing.
    LibraryModel { id: librarySongs; filter: page.query; section: page.scope === "library" ? "songs" : "none" }
    LibraryModel { id: libraryCards; filter: page.query; section: page.scope === "library" ? "all" : "none" }

    Column {
        id: top
        x: Theme.spacing.xl
        y: Theme.spacing.l
        width: parent.width - Theme.spacing.xl * 2
        spacing: Theme.spacing.l
        Item {
            width: parent.width
            height: Math.max(heading.implicitHeight, scopeToggle.implicitHeight)
            Label {
                id: heading
                anchors.left: parent.left
                anchors.right: scopeToggle.left
                anchors.rightMargin: Theme.spacing.l
                anchors.verticalCenter: parent.verticalCenter
                role: "display"
                text: qsTr("Results for “%1”").arg(page.query)
            }
            SegmentedControl {
                id: scopeToggle
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                accessibleName: qsTr("Search scope")
                model: [qsTr("YouTube Music"), qsTr("Your library")]
                currentIndex: page.scope === "library" ? 1 : 0
                onActivated: (i) => page.scope = i === 1 ? "library" : "ytm"
            }
        }
        // Filter chips (YouTube Music scope).
        Flow {
            width: parent.width
            spacing: Theme.spacing.s
            visible: page.scope === "ytm" && shelves.chips.length > 0
            Chip {
                text: qsTr("All")
                checked: page.activeChip === ""
                onClicked: page.filterBy("", "")
            }
            Repeater {
                model: shelves.chips
                delegate: Chip {
                    required property var modelData
                    text: modelData.label
                    checked: page.activeChip === modelData.label
                    onClicked: page.filterBy(modelData.label, modelData.params)
                }
            }
        }
    }

    // --- YouTube Music scope ---
    ListView {
        id: results
        anchors.top: top.bottom
        anchors.topMargin: Theme.spacing.l
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        visible: page.scope === "ytm"
        clip: true
        spacing: Theme.spacing.xxl
        boundsBehavior: Flickable.StopAtBounds
        leftMargin: Theme.spacing.xl
        rightMargin: Theme.spacing.xl
        bottomMargin: Theme.spacing.xxl
        model: shelves

        header: Column {
            width: results.width - results.leftMargin - results.rightMargin
            spacing: Theme.spacing.l
            bottomPadding: Theme.spacing.l
            Label {
                visible: page.activeChip === "" && shelves.topResult.title !== undefined
                role: "headline"
                text: qsTr("Top result")
            }
            Card {
                visible: page.activeChip === "" && shelves.topResult.title !== undefined
                card: shelves.topResult
                artSize: 160
                onOpened: (c) => page.openCard(c)
                onMenuRequested: (c, x, y) => page.cardMenu(c, x, y)
            }
            Column {
                visible: shelves.loading && shelves.count === 0
                spacing: Theme.spacing.m
                Skeleton { width: 260; height: 28 }
                Repeater { model: 5; delegate: Skeleton { width: 520; height: 48; radius: Theme.radius.s } }
            }
            Label {
                visible: shelves.error !== ""
                color: Theme.danger
                text: qsTr("Couldn't search: %1").arg(shelves.error)
            }
            Button {
                visible: shelves.error !== ""
                variant: "tonal"
                text: qsTr("Try again")
                onClicked: shelves.reload()
            }
            EmptyState {
                anchors.horizontalCenter: parent.horizontalCenter
                visible: !shelves.loading && shelves.error === "" && shelves.count === 0 && page.searchedYtm
                         && (page.activeChip !== "" || shelves.topResult.title === undefined)
                iconName: "search"
                title: qsTr("No results")
                body: page.activeChip !== "" ? qsTr("Nothing under “%1”. Try All.").arg(page.activeChip) : qsTr("Check the spelling, or try other words.")
            }
        }

        delegate: Column {
            id: shelf
            required property var model
            required property int index
            readonly property bool filtered: page.activeChip !== ""
            readonly property var cards: shelf.model.cards || []
            readonly property var tracks: shelf.model.tracks || []
            width: results.width - results.leftMargin - results.rightMargin
            spacing: Theme.spacing.m

            // Unfiltered: carousels per category. Filtered: one category, laid out as a grid.
            ShelfCarousel {
                visible: !shelf.filtered && shelf.cards.length > 0
                width: shelf.width
                shelf: ({ title: shelf.model.title, strapline: shelf.model.strapline, moreBrowseId: "", cards: shelf.cards })
                onCardOpened: (c) => page.openCard(c)
                onCardMenu: (c, x, y) => page.cardMenu(c, x, y)
            }
            Label {
                visible: (shelf.filtered && shelf.cards.length > 0) || (shelf.cards.length === 0 && shelf.tracks.length > 0)
                role: "headline"
                text: shelf.model.title
            }
            Flow {
                visible: shelf.filtered && shelf.cards.length > 0
                width: shelf.width
                spacing: Theme.spacing.l
                Repeater {
                    model: shelf.filtered ? shelf.cards : []
                    delegate: Card {
                        required property var modelData
                        card: modelData
                        artSize: 168
                        onOpened: (c) => page.openCard(c)
                        onMenuRequested: (c, x, y) => page.cardMenu(c, x, y)
                    }
                }
            }
            Repeater {
                model: shelf.filtered ? shelf.tracks : shelf.tracks.slice(0, 6)
                delegate: TrackRow {
                    required property var modelData
                    required property int index
                    width: shelf.width
                    track: modelData
                    current: PlayerBridge.videoId !== "" && PlayerBridge.videoId === modelData.videoId
                    onPlay: EngineBridge.playTracks(shelf.tracks, index, qsTr("Search: %1").arg(page.query))
                    onMenuRequested: (x, y) => page.trackMenu(modelData, x, y)
                    onArtistClicked: (id) => page.router.go("artist", { channelId: id })
                    onAlbumClicked: (id) => page.router.go("album", { browseId: id })
                }
            }
        }
    }

    // --- Library scope (local, instant) ---
    ListView {
        id: local
        activeFocusOnTab: true // one Tab stop; Up/Down move between songs (9.8)
        keyNavigationEnabled: true
        Accessible.role: Accessible.List
        Accessible.name: qsTr("Results in your library")
        anchors.top: top.bottom
        anchors.topMargin: Theme.spacing.l
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        visible: page.scope === "library"
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        leftMargin: Theme.spacing.xl
        rightMargin: Theme.spacing.xl
        bottomMargin: Theme.spacing.xxl
        reuseItems: true
        model: page.scope === "library" ? librarySongs : null

        header: Column {
            width: local.width - local.leftMargin - local.rightMargin
            topPadding: Theme.spacing.xl
            spacing: Theme.spacing.m
            bottomPadding: Theme.spacing.l
            EmptyState {
                objectName: "searchLibrarySignedOut"
                anchors.horizontalCenter: parent.horizontalCenter
                visible: !EngineBridge.signedIn && librarySongs.totalCount === 0 && libraryCards.totalCount === 0
                iconName: "library"
                title: qsTr("Search your own library")
                body: qsTr("Sign in and sync once: then this searches your playlists and liked songs on this computer, instantly and offline.")
                actionText: qsTr("Sign in")
                onActionClicked: EngineBridge.signIn()
            }
            EmptyState {
                anchors.horizontalCenter: parent.horizontalCenter
                visible: (EngineBridge.signedIn || librarySongs.totalCount > 0 || libraryCards.totalCount > 0)
                         && librarySongs.count === 0 && libraryCards.count === 0
                iconName: "search"
                title: qsTr("Not in your library")
                body: qsTr("Nothing you've saved matches “%1”.").arg(page.query)
                actionText: qsTr("Search YouTube Music")
                actionIcon: "search"
                onActionClicked: page.scope = "ytm"
            }
            Label { visible: libraryCards.count > 0; role: "headline"; text: qsTr("Playlists, albums and artists") }
            Flow {
                visible: libraryCards.count > 0
                width: parent.width
                spacing: Theme.spacing.l
                Repeater {
                    model: page.scope === "library" ? libraryCards : null
                    delegate: Card {
                        required property var model
                        card: ({ kind: model.kind, title: model.title, subtitle: model.subtitle, browseId: model.browseId,
                                 playlistId: model.playlistId, videoId: model.videoId, thumbnail: model.thumbnail })
                        artSize: 140
                        onOpened: (c) => page.openCard(c)
                        onMenuRequested: (c, x, y) => page.cardMenu(c, x, y)
                    }
                }
            }
            Item { width: 1; height: Theme.spacing.s; visible: libraryCards.count > 0 && librarySongs.count > 0 }
            Label { visible: librarySongs.count > 0; role: "headline"; text: qsTr("Songs") }
        }
        delegate: TrackRow {
            required property var model
            required property int index
            rovingFocus: true
            focus: ListView.isCurrentItem
            onActiveFocusChanged: if (activeFocus) ListView.view.currentIndex = index
            width: local.width - local.leftMargin - local.rightMargin
            track: model
            current: PlayerBridge.videoId !== "" && PlayerBridge.videoId === model.videoId
            onPlay: librarySongs.playAt(index)
            onMenuRequested: (x, y) => page.trackMenu(librarySongs.get(index), x, y)
            onArtistClicked: (id) => page.router.go("artist", { channelId: id })
            onAlbumClicked: (id) => page.router.go("album", { browseId: id })
        }
    }
}
