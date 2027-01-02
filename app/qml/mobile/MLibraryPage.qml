import QtQuick
import YtmDesktop

// Library on a phone (14.6.3, MOBILE_UX.md "Library"; ADR-0308). A row of chips picks one
// section at a time: Playlists, Songs, Albums, Artists, Subscriptions and Downloads (it opens on
// the Settings "Library opens on" choice). Under the chips: the sort order (a sheet), the count
// and the list / grid toggle (remembered in `library.layout`). Playlists starts with a
// Downloads row and has a New playlist button within thumb reach; Songs and Downloads start
// with Play and Shuffle. Pull down to sync the library.
//
// Downloads lists what the engine already keeps offline (Actions.downloads, the cache
// inventory): play, shuffle, and swipe a song away to remove its download, with Undo (the
// removal waits for the snackbar, ADR-0306). Offline mode proper is 14.7.
//
// Data: LibraryModel and Actions; with the preview's fixtures, stand-ins (ADR-0305).
MPage {
    id: page
    title: qsTr("Library")

    readonly property var allSections: [
        { key: "playlists", label: qsTr("Playlists") },
        { key: "songs", label: qsTr("Songs") },
        { key: "albums", label: qsTr("Albums") },
        { key: "artists", label: qsTr("Artists") },
        { key: "subscriptions", label: qsTr("Subscriptions") },
        { key: "downloads", label: qsTr("Downloads") }
    ]
    /** Offline, what still plays comes first (14.7.3). */
    readonly property var sections: MOffline.active ? [allSections[allSections.length - 1]].concat(allSections.slice(0, -1)) : allSections
    /** The user picked a section: going offline doesn't move them any more. */
    property bool sectionChosen: false
    onVisibleChanged: if (visible && MOffline.active && !sectionChosen) section = "downloads"
    property string section: {
        if (MOffline.active)
            return "downloads"
        const start = String(AppSettings.value("library.default_tab") || "playlists")
        return allSections.some(s => s.key === start) ? start : "playlists"
    }
    property string sort: "default"
    property string layout: String(AppSettings.value("library.layout") || "list") === "grid" ? "grid" : "list"
    readonly property bool isDownloads: section === "downloads"
    readonly property bool isSongs: section === "songs"
    /** Songs and downloads are always rows; card sections follow the toggle. */
    readonly property bool showGrid: layout === "grid" && !isSongs && !isDownloads
    readonly property string sectionLabel: (sections.find(s => s.key === section) || sections[0]).label

    readonly property var fixtures: demo ? demo.library || null : null
    property var fake: null
    readonly property var src: fake ? fake : real
    readonly property bool signedIn: fixtures ? fixtures.signedIn : EngineBridge.signedIn
    readonly property bool syncing: fixtures ? fakeSync.running : EngineBridge.syncing === true
    readonly property var items: isDownloads ? downloadsModel : src
    readonly property int shownCount: isDownloads ? downloadsModel.count - (pendingKey !== "" ? 1 : 0) : src.count
    readonly property string modelSection: isDownloads ? "playlists" : section

    flickable: showGrid ? grid : list

    onReadyChanged: attach()
    onDemoChanged: attach()
    function attach() {
        if (!ready || fake || !fixtures)
            return
        const m = fixtures.makeLibrary(page, modelSection)
        m.section = Qt.binding(() => page.modelSection)
        m.sort = Qt.binding(() => page.sort)
        fake = m
    }
    onSectionChanged: {
        commitRemoval()
        // Not sortOptions: that binding may not have caught up with the new section yet.
        if (!sortOptionsFor(section).some(o => o.key === sort))
            sort = "default"
    }
    Component.onDestruction: commitRemoval()

    LibraryModel {
        id: real
        section: page.modelSection
        sort: page.sort
    }

    function setLayout(value) {
        layout = value
        AppSettings.setValue("library.layout", value)
    }
    readonly property var sortOptions: sortOptionsFor(section)
    /** The orders a section offers: albums add year, songs add album; all have the basic three. */
    function sortOptionsFor(section) {
        const base = [{ key: "default", label: qsTr("Recent activity") }, { key: "title", label: qsTr("A to Z") }, { key: "titleDesc", label: qsTr("Z to A") }]
        if (section === "songs")
            return base.concat([{ key: "artist", label: qsTr("Artist") }, { key: "album", label: qsTr("Album") }])
        if (section === "albums")
            return base.concat([{ key: "artist", label: qsTr("Artist") }, { key: "year", label: qsTr("Year") }])
        return base
    }
    readonly property string sortLabel: (sortOptions.find(o => o.key === sort) || sortOptions[0]).label

    function countText(n) {
        switch (section) {
        case "playlists": return n === 1 ? qsTr("1 playlist") : qsTr("%1 playlists").arg(n)
        case "albums": return n === 1 ? qsTr("1 album") : qsTr("%1 albums").arg(n)
        case "artists":
        case "subscriptions": return n === 1 ? qsTr("1 artist") : qsTr("%1 artists").arg(n)
        default: return n === 1 ? qsTr("1 song") : qsTr("%1 songs").arg(n)
        }
    }
    function sizeText(bytes) {
        if (bytes >= 1073741824)
            return qsTr("%1 GB").arg((bytes / 1073741824).toFixed(1))
        return qsTr("%1 MB").arg(Math.max(0.1, bytes / 1048576).toFixed(1))
    }
    function playTracks(tracks, index, title) {
        if (tracks.length === 0)
            return
        if (fixtures)
            fixtures.playTracks(tracks, index, title)
        else
            EngineBridge.playTracks(tracks, index, title)
    }
    function sync() {
        if (fixtures)
            fakeSync.restart()
        else if (signedIn)
            EngineBridge.syncLibrary()
    }
    Timer { id: fakeSync; interval: 900 }

    /** Opens a card section's row: its own page, with what we know so the header shows at once. */
    function open(card) {
        if (!card)
            return
        const seed = { title: card.title || "", subtitle: card.subtitle || "", thumbnail: card.thumbnail || "", tint: card.tint || "" }
        switch (card.kind) {
        case "playlist":
            nav.go("playlist", Object.assign(seed, { playlistId: card.playlistId || String(card.browseId || "").replace(/^VL/, "") }))
            break
        case "album":
        case "single":
            nav.go("album", Object.assign(seed, { browseId: card.browseId }))
            break
        case "artist":
            nav.go("artist", Object.assign(seed, { channelId: card.browseId }))
            break
        default:
            nav.openCard(card)
        }
    }

    // --- Downloads ---
    readonly property var downloadRows: (fixtures ? fixtures.downloads : Actions.downloads) || []
    /** Unfinished downloads (the running one first, failed ones last) and the line above them. */
    readonly property var queueRows: (fixtures ? fixtures.downloadQueue : Actions.downloadQueue) || []
    readonly property var queueState: (fixtures ? fixtures.downloadSummary : Actions.downloadSummary) || ({})
    readonly property int queuePending: queueState.pending || 0
    readonly property string queueText: {
        if (queuePending === 0)
            return queueRows.length === 1 ? qsTr("1 download failed") : qsTr("%1 downloads failed").arg(queueRows.length)
        if (queueState.waitingForNetwork || MOffline.active)
            return MOffline.active ? qsTr("%1 waiting for a connection").arg(queuePending) : qsTr("%1 waiting for Wi-Fi").arg(queuePending)
        return qsTr("Downloading %1 of %2").arg(Math.min((queueState.done || 0) + 1, queueState.total || queuePending)).arg(queueState.total || queuePending)
    }
    readonly property real downloadBytes: downloadRows.reduce((sum, d) => sum + (d.videoId === pendingKey ? 0 : Number(d.bytes || 0)), 0)
    function fillDownloads() { downloadsModel.setRows(downloadRows.map(d => Object.assign({ kind: "song", durationLabel: "" }, d))) }
    onDownloadRowsChanged: fillDownloads()
    Component.onCompleted: fillDownloads()
    MapListModel { id: downloadsModel }
    function downloadTracks() {
        const out = []
        for (let i = 0; i < downloadsModel.count; ++i) {
            const d = downloadsModel.get(i)
            if (d.videoId !== pendingKey)
                out.push({ videoId: d.videoId, title: d.title, artistsText: d.artistsText || "", thumbnail: d.thumbnail || "", artists: [] })
        }
        return out
    }
    function shuffled(tracks) {
        const t = tracks.slice()
        for (let i = t.length - 1; i > 0; --i) {
            const j = Math.floor(Math.random() * (i + 1))
            const x = t[i]
            t[i] = t[j]
            t[j] = x
        }
        return t
    }
    /** The download hidden while its removal waits for Undo ({key, row}), or null. */
    property var pendingRemoval: null
    readonly property string pendingKey: pendingRemoval ? pendingRemoval.key : ""
    function removeDownload(at) {
        commitRemoval()
        const row = downloadsModel.get(at)
        if (!row || !row.videoId)
            return
        pendingRemoval = { key: row.videoId, row: row }
        removalTimer.restart()
        page.toast(qsTr("Removed the download of %1").arg(row.title || ""), qsTr("Undo"), () => page.undoRemoval(row.videoId))
    }
    function undoRemoval(key) {
        if (!pendingRemoval || pendingRemoval.key !== key)
            return
        removalTimer.stop()
        pendingRemoval = null
    }
    function commitRemoval() {
        if (!pendingRemoval)
            return
        const p = pendingRemoval
        pendingRemoval = null
        removalTimer.stop()
        try {
            if (fixtures)
                fixtures.removeDownload(p.key)
            else
                Actions.setDownloaded(p.row, false)
        } catch (e) {
            // Torn down mid-way: nothing left to tell.
        }
    }
    // The snackbar's longest life (10 s with a screen reader) plus a margin.
    Timer { id: removalTimer; interval: 10500; onTriggered: page.commitRemoval() }

    // --- Chips and tools: fixed above the content ---
    Item {
        id: top
        width: parent.width
        height: topColumn.height
        z: 2
        Rectangle { anchors.fill: parent; color: Theme.background }
        Column {
            id: topColumn
            width: parent.width
            ListView {
                id: chips
                objectName: "libraryChips"
                width: parent.width
                // A chip's height (48 dp, more at big font sizes), plus a little air.
                height: Math.max(MTokens.touchTarget, MTokens.lineHeight("label") + 2 * MTokens.space.s) + MTokens.space.s
                orientation: ListView.Horizontal
                leftMargin: page.sideMargin
                rightMargin: page.sideMargin
                spacing: MTokens.space.s
                boundsBehavior: Flickable.StopAtBounds
                model: page.sections
                currentIndex: page.sections.findIndex(s => s.key === page.section)
                highlightFollowsCurrentItem: false
                onCurrentIndexChanged: positionViewAtIndex(currentIndex, ListView.Contain)
                Accessible.role: Accessible.PageTabList
                Accessible.name: qsTr("Library sections")
                delegate: MChip {
                    required property var modelData
                    objectName: "libraryChip_" + modelData.key
                    anchors.verticalCenter: parent ? parent.verticalCenter : undefined
                    text: modelData.label
                    iconName: modelData.key === "downloads" ? "downloaded" : ""
                    checkable: true
                    checked: page.section === modelData.key
                    Accessible.role: Accessible.PageTab
                    onClicked: {
                        page.sectionChosen = true
                        page.section = modelData.key
                        checked = Qt.binding(() => page.section === modelData.key)
                    }
                }
            }
            // Sort, count, layout.
            Item {
                width: parent.width
                height: visible ? Math.max(MTokens.touchTarget, sortButton.height, countText.implicitHeight) : 0
                visible: page.signedIn || page.isDownloads
                MButton {
                    id: sortButton
                    objectName: "librarySort"
                    x: page.sideMargin - MTokens.space.m
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.min(implicitWidth, parent.width * 0.55)
                    visible: !page.isDownloads
                    variant: "text"
                    iconName: "sort"
                    text: page.sortLabel
                    Accessible.name: qsTr("Sort: %1").arg(page.sortLabel)
                    onClicked: sortSheet.open(sortButton)
                }
                MText {
                    id: countText
                    objectName: "libraryCount"
                    anchors.left: page.isDownloads ? parent.left : sortButton.right
                    anchors.leftMargin: page.isDownloads ? page.sideMargin : MTokens.space.s
                    anchors.right: layoutButton.visible ? layoutButton.left : parent.right
                    anchors.rightMargin: layoutButton.visible ? 0 : page.sideMargin
                    anchors.verticalCenter: parent.verticalCenter
                    horizontalAlignment: page.isDownloads ? Text.AlignLeft : Text.AlignRight
                    role: "caption"
                    secondary: true
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    text: page.isDownloads ? (page.shownCount > 0 ? qsTr("%1 • %2").arg(page.countText(page.shownCount)).arg(page.sizeText(page.downloadBytes)) : "")
                                           : (page.src.count > 0 ? page.countText(page.src.count) : "")
                }
                MIconButton {
                    id: layoutButton
                    objectName: "libraryLayout"
                    anchors.right: parent.right
                    anchors.rightMargin: page.sideMargin - MTokens.space.s
                    anchors.verticalCenter: parent.verticalCenter
                    visible: !page.isSongs && !page.isDownloads
                    iconName: page.layout === "grid" ? "list-view" : "grid-view"
                    text: page.layout === "grid" ? qsTr("Show as list") : qsTr("Show as grid")
                    onClicked: page.setLayout(page.layout === "grid" ? "list" : "grid")
                }
            }
        }
    }

    // --- Above the rows or cards: pinned Downloads, Play / Shuffle, empty states ---
    Component {
        id: headerComponent
        Column {
            width: page.width
            MListRow {
                objectName: "libraryDownloadsRow"
                width: parent.width
                visible: page.section === "playlists" && (page.signedIn || MOffline.active)
                size: "twoLine"
                leading: "icon"
                iconName: "downloaded"
                kindLabel: qsTr("Playlist")
                title: qsTr("Downloads")
                subtitle: page.downloadRows.length > 0 ? (page.downloadRows.length === 1 ? qsTr("1 song") : qsTr("%1 songs").arg(page.downloadRows.length))
                                                       : qsTr("Songs kept on this phone")
                showMore: false
                onClicked: page.section = "downloads"
            }
            // What isn't here yet: how far the queue is, and its songs (the next 20).
            Column {
                objectName: "downloadQueue"
                width: parent.width
                visible: page.isDownloads && page.queueRows.length > 0
                Item {
                    width: parent.width
                    implicitHeight: Math.max(queueText.implicitHeight + 2 * MTokens.space.s, queueAction.height)
                    MText {
                        id: queueText
                        objectName: "downloadQueueText"
                        anchors.left: parent.left
                        anchors.leftMargin: page.sideMargin
                        anchors.right: queueAction.left
                        anchors.rightMargin: MTokens.space.s
                        anchors.verticalCenter: parent.verticalCenter
                        role: "body"
                        secondary: true
                        wrapMode: Text.Wrap
                        text: page.queueText
                    }
                    MButton {
                        id: queueAction
                        objectName: "downloadQueueAction"
                        anchors.right: parent.right
                        anchors.rightMargin: page.sideMargin - MTokens.space.m
                        anchors.verticalCenter: parent.verticalCenter
                        variant: "text"
                        text: page.queuePending > 0 ? qsTr("Cancel all") : qsTr("Retry all")
                        onClicked: page.queuePending > 0 ? Actions.cancelDownloads() : Actions.retryDownloads()
                    }
                }
                Repeater {
                    model: page.isDownloads ? page.queueRows.slice(0, 20) : []
                    delegate: MListRow {
                        id: queueRow
                        required property var modelData
                        required property int index
                        objectName: "downloadQueueRow_" + index
                        width: page.width
                        size: "song"
                        kindLabel: qsTr("Song")
                        title: modelData.title || ""
                        subtitle: modelData.state === "failed" && modelData.error ? modelData.error : (modelData.artistsText || "")
                        artworkUrl: modelData.thumbnail || ""
                        artworkTint: modelData.tint || Theme.surfaceRaised
                        Accessible.description: trackState
                        download: {
                            const live = Actions.downloadActivity >= 0 ? Actions.downloadStatus(modelData.videoId) : ({})
                            return live.state ? live : ({ state: modelData.state, progress: modelData.progress || 0 })
                        }
                        onClicked: if (modelData.state === "failed") Actions.setDownloaded(modelData, true)
                        onMoreRequested: anchor => ItemMenus.openTrack(Object.assign({ artists: [] }, modelData), anchor, 0, 0, null)
                    }
                }
            }
            Grid {
                id: playRow
                x: page.sideMargin
                visible: (page.isSongs && page.src.count > 0) || (page.isDownloads && page.shownCount > 0)
                spacing: MTokens.space.s
                topPadding: MTokens.space.xs
                bottomPadding: MTokens.space.s
                readonly property real room: page.width - 2 * page.sideMargin
                readonly property real half: (room - spacing) / 2
                readonly property bool sideBySide: Math.max(libPlay.implicitWidth, libShuffle.implicitWidth) <= half
                columns: sideBySide ? 2 : 1
                MButton {
                    id: libPlay
                    objectName: "libraryPlay"
                    width: playRow.sideBySide ? playRow.half : playRow.room
                    iconName: "play"
                    text: qsTr("Play")
                    Accessible.name: qsTr("Play %1").arg(page.sectionLabel)
                    onClicked: page.isDownloads ? page.playTracks(page.downloadTracks(), 0, qsTr("Downloads")) : page.src.playAt(0)
                }
                MButton {
                    id: libShuffle
                    objectName: "libraryShuffle"
                    width: playRow.sideBySide ? playRow.half : playRow.room
                    variant: "tonal"
                    iconName: "shuffle"
                    text: qsTr("Shuffle")
                    Accessible.name: qsTr("Shuffle %1").arg(page.sectionLabel)
                    onClicked: page.isDownloads ? page.playTracks(page.shuffled(page.downloadTracks()), 0, qsTr("Downloads")) : page.src.shuffleAll()
                }
            }
            MEmptyState {
                objectName: "librarySignedOut"
                width: parent.width
                visible: !page.signedIn && !page.isDownloads
                iconName: "library"
                title: qsTr("Sign in to see your library")
                body: qsTr("Your playlists, songs, albums and artists. Downloads work without an account.")
                actionText: qsTr("Sign in")
                onActionClicked: EngineBridge.signIn()
            }
            MEmptyState {
                objectName: "libraryEmpty"
                width: parent.width
                visible: page.signedIn && !page.isDownloads && page.src.count === 0
                iconName: page.isSongs ? "play" : page.section === "playlists" ? "playlist-add" : page.section === "albums" ? "album" : "person"
                title: page.syncing ? qsTr("Syncing your library") : qsTr("Nothing here yet")
                body: page.syncing ? "" : page.section === "playlists" ? qsTr("Make one with New playlist, or save one from its page.")
                                         : page.section === "subscriptions" ? qsTr("Artists you subscribe to show up here.")
                                         : qsTr("What you like and save shows up here.")
            }
            MEmptyState {
                objectName: "downloadsEmpty"
                width: parent.width
                visible: page.isDownloads && page.shownCount === 0 && page.queueRows.length === 0
                iconName: "download"
                title: qsTr("No downloads yet")
                body: qsTr("Download songs, albums and playlists from their ⋮ menu to play them without a connection.")
            }
        }
    }

    // --- Rows ---
    ListView {
        id: list
        objectName: "libraryList"
        anchors.top: top.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        visible: !page.showGrid
        bottomMargin: page.bottomClearance + (fab.visible ? fab.height + MTokens.space.l : 0)
        model: page.showGrid ? null : page.items
        header: headerComponent
        Accessible.role: Accessible.List
        Accessible.name: page.sectionLabel
        delegate: MSwipeRow {
            id: swipe
            required property int index
            required property var model
            readonly property bool hiddenRow: page.isDownloads && page.pendingKey !== "" && model.videoId === page.pendingKey
            readonly property bool card: !page.isSongs && !page.isDownloads
            width: list.width
            height: hiddenRow ? 0 : row.height
            visible: !hiddenRow
            swipeEnabled: page.isDownloads
            removeText: qsTr("Remove download")
            a11yActions: row.a11yActions
            onRemoveRequested: page.removeDownload(index)
            onHiddenRowChanged: if (!hiddenRow) reset()
            MListRow {
                id: row
                objectName: "libraryRow_" + swipe.index
                width: swipe.width
                size: swipe.card ? "twoLine" : "song"
                leading: swipe.model.kind === "artist" ? "avatar" : "artwork"
                kindLabel: swipe.card ? ({ playlist: qsTr("Playlist"), album: qsTr("Album"), single: qsTr("Single"), artist: qsTr("Artist") }[swipe.model.kind] || "") : qsTr("Song")
                title: swipe.model.title || ""
                subtitle: page.isDownloads ? [swipe.model.artistsText || "", page.sizeText(Number(swipe.model.bytes || 0))].filter(s => s !== "").join(" • ")
                        : page.isSongs ? (swipe.model.artistsText || "")
                        : [swipe.model.subtitle || "", swipe.model.kind === "album" ? (swipe.model.year || "") : ""].filter(s => s !== "").join(" • ")
                artworkUrl: swipe.model.thumbnail || ""
                artworkTint: swipe.model.tint || Theme.surfaceRaised
                trailingText: page.isSongs ? (swipe.model.durationLabel || "") : ""
                a11yActions: page.isDownloads ? [{ name: qsTr("Remove download"), run: () => swipe.remove() }, { name: qsTr("More options"), run: () => row.moreRequested(row) }]
                                              : [{ name: qsTr("More options"), run: () => row.moreRequested(row) }]
                trackId: swipe.card || page.isDownloads ? "" : (swipe.model.videoId || "")
                onActivated: {
                    if (page.isDownloads) {
                        const tracks = page.downloadTracks()
                        page.playTracks(tracks, Math.max(0, tracks.findIndex(t => t.videoId === swipe.model.videoId)), qsTr("Downloads"))
                    } else if (page.isSongs) {
                        page.src.playAt(swipe.index)
                    } else {
                        page.open(page.items.get(swipe.index))
                    }
                }
                onMoreRequested: anchor => {
                    const item = page.items.get(swipe.index)
                    if (page.isDownloads)
                        ItemMenus.openTrack(Object.assign({ artists: [] }, item), anchor, 0, 0, { remove: () => swipe.remove(), removeText: qsTr("Remove download") })
                    else
                        page.menuRequested(item, anchor)
                }
            }
        }
    }

    // --- Cards: as many 152 dp columns as fit, at least two ---
    GridView {
        id: grid
        objectName: "libraryGrid"
        readonly property real gap: MTokens.space.m
        anchors.top: top.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: page.sideMargin
        // The last column's gap hangs past the margin, so the cards line up with it.
        anchors.rightMargin: page.sideMargin - gap
        visible: page.showGrid
        bottomMargin: page.bottomClearance + (fab.visible ? fab.height + MTokens.space.l : 0)
        model: page.showGrid ? page.items : null
        readonly property int columns: Math.max(2, Math.floor(width / (MTokens.cardArtwork + gap)))
        cellWidth: Math.floor(width / columns)
        cellHeight: tallest + gap
        /** The tallest card (two-line title and subtitle) sets the row height. */
        property real tallest: cellWidth
        header: Item {
            width: grid.width
            height: gridHeader.height
            Loader { id: gridHeader; x: -page.sideMargin; active: page.showGrid; sourceComponent: headerComponent }
        }
        Accessible.role: Accessible.List
        Accessible.name: page.sectionLabel
        delegate: Item {
            id: cell
            required property int index
            required property var model
            width: grid.cellWidth
            height: grid.cellHeight
            MCard {
                id: gridCard
                objectName: "libraryCard_" + cell.index
                artSize: cell.width - grid.gap
                title: cell.model.title || ""
                subtitle: cell.model.subtitle || ""
                kindLabel: ({ playlist: qsTr("Playlist"), album: qsTr("Album"), single: qsTr("Single"), artist: qsTr("Artist") }[cell.model.kind] || "")
                artworkUrl: cell.model.thumbnail || ""
                artworkTint: cell.model.tint || Theme.surfaceRaised
                round: cell.model.kind === "artist"
                onImplicitHeightChanged: if (implicitHeight > grid.tallest) grid.tallest = implicitHeight
                Component.onCompleted: if (implicitHeight > grid.tallest) grid.tallest = implicitHeight
                onClicked: page.open(page.items.get(cell.index))
                onMoreRequested: anchor => page.menuRequested(page.items.get(cell.index), anchor)
            }
        }
    }

    MPullToRefresh {
        id: refresher
        target: page.flickable
        y: top.height
        onRefreshRequested: page.sync()
    }
    Timer {
        interval: 400
        repeat: true
        running: refresher.refreshing
        onTriggered: if (!page.syncing) refresher.refreshing = false
    }

    // New playlist: an extended FAB in thumb reach, above the mini player.
    MButton {
        id: fab
        objectName: "libraryNewPlaylist"
        visible: page.section === "playlists" && page.signedIn
        anchors.right: parent.right
        anchors.rightMargin: page.sideMargin
        anchors.bottom: parent.bottom
        anchors.bottomMargin: page.bottomClearance + MTokens.space.s
        z: 3
        iconName: "add"
        text: qsTr("New playlist")
        onClicked: if (ItemMenus.host && typeof ItemMenus.host.openNewPlaylist === "function") ItemMenus.host.openNewPlaylist(fab)
    }

    MOptionSheet {
        id: sortSheet
        objectName: "librarySortSheet"
        host: page
        title: qsTr("Sort by")
        options: page.sortOptions
        current: page.sort
        onChosen: key => page.sort = key
    }
}
