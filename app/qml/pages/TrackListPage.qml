import QtQuick
import YtmDesktop

// Playlist / album / liked songs (7.7, 7.8): header (art, type, title, owner, year, count,
// duration, description), Play / Shuffle / Radio / Download, and, for owned playlists, Edit
// (rename, privacy) plus per-row move up/down and remove. Albums number their tracks and show
// "Releases for you"-style carousels under the list.
//
// The whole list loads in the background after the first batch ("Loading all N songs…",
// ADR-0037). The in-playlist search is the title-bar field (ADR-0038): this page is its
// `scope` (searchScopeName, setSearch, searchNoMatches, searchComplete, focusResults).
ListView {
    id: page
    required property var router
    // The track list is one Tab stop after the header's buttons; Up/Down move between rows (9.8).
    activeFocusOnTab: true
    keyNavigationEnabled: true
    Accessible.role: Accessible.List
    Accessible.name: page.searchScopeName
    property string kind: "playlist"   // "playlist", "album", "liked"
    property string sourceId: ""
    property bool editing: false
    /** What the clicked card already told us (title, thumbnail): shown until the header loads (ADR-0039). */
    property var seed: ({})
    signal trackMenu(var track, real x, real y)
    signal toast(string text)
    /** "Search YouTube Music for …" from the no-match row: the shell runs it as a global search. */
    signal globalSearchRequested(string text)

    readonly property alias collection: tracks
    readonly property var head: tracks.header
    readonly property bool isAlbum: (head.kind || page.kind) === "album"

    // --- The title-bar search's scope (ADR-0038) ---
    readonly property string searchScopeName: head.title || (isAlbum ? qsTr("this album") : qsTr("this playlist"))
    readonly property string searchText: tracks.filter.trim()
    readonly property bool searchNoMatches: searchText !== "" && tracks.count === 0
    /** Every track is loaded, so "no matches" is final. */
    readonly property bool searchComplete: !tracks.loading && !tracks.loadingAll
    function setSearch(text) { tracks.filter = text }
    function focusResults() {
        if (tracks.count === 0)
            return false
        page.currentIndex = 0
        page.forceActiveFocus()
        return true
    }

    clip: true
    boundsBehavior: Flickable.StopAtBounds
    leftMargin: Theme.spacing.xl
    rightMargin: Theme.spacing.xl
    bottomMargin: Theme.spacing.xxl
    reuseItems: true
    // The list opens from what is known (memory, the synced library) and a refresh, an owner
    // edit or a library sync arrives as a diff (ADR-0180): songs that appear fade and grow in,
    // gone ones fade out and the rest slide to make room. Theme.motion tokens only (0 = off).
    add: Transition {
        objectName: "trackAdd"
        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.list; easing.type: Easing.OutCubic }
        NumberAnimation { property: "scale"; from: 0.98; to: 1; duration: Theme.motion.list; easing.type: Easing.OutCubic }
    }
    remove: Transition {
        objectName: "trackRemove"
        NumberAnimation { property: "opacity"; to: 0; duration: Theme.motion.list }
    }
    displaced: Transition {
        objectName: "trackDisplaced"
        NumberAnimation { property: "y"; duration: Theme.motion.list; easing.type: Easing.OutCubic }
        NumberAnimation { properties: "opacity,scale"; to: 1; duration: Theme.motion.list }
    }
    move: Transition {
        objectName: "trackMove"
        NumberAnimation { property: "y"; duration: Theme.motion.list; easing.type: Easing.OutCubic }
        NumberAnimation { properties: "opacity,scale"; to: 1; duration: Theme.motion.list }
    }
    model: CollectionPageModel {
        id: tracks
        kind: page.kind === "playlist" && page.sourceId === "LM" ? "liked" : page.kind
        sourceId: page.sourceId
        onToast: (message) => page.toast(message)
        onHeaderChanged: if (!editable) page.editing = false
    }

    header: Column {
        width: page.width - page.leftMargin - page.rightMargin
        spacing: Theme.spacing.l
        topPadding: Theme.spacing.xl
        bottomPadding: Theme.spacing.m

        Row {
            width: parent.width
            spacing: Theme.spacing.xl
            Artwork {
                width: 224
                height: 224
                url: page.head.thumbnail || page.seed.thumbnail || ""
                sizePx: 544
                radius: Theme.radius.l
            }
            Column {
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width - 224 - Theme.spacing.xl
                spacing: Theme.spacing.s
                Label {
                    visible: text !== ""
                    role: "caption"
                    secondary: true
                    font.letterSpacing: 1
                    text: String(page.head.typeLabel || "").toUpperCase()
                }
                Label {
                    width: parent.width
                    role: "display"
                    text: page.head.title || page.seed.title || (tracks.loading ? "" : qsTr("Untitled"))
                }
                // Owner / album artists: links to the artist page when YTM links them.
                Label {
                    width: parent.width
                    visible: text !== ""
                    role: "title"
                    text: page.head.owner || ""
                    color: (page.head.ownerId || "") !== "" ? Theme.textPrimary : Theme.textSecondary
                    TapHandler {
                        enabled: String(page.head.ownerId || "").startsWith("UC")
                        onTapped: page.router.go("artist", { channelId: page.head.ownerId, title: page.head.owner })
                    }
                    HoverHandler { cursorShape: String(page.head.ownerId || "").startsWith("UC") ? Qt.PointingHandCursor : Qt.ArrowCursor }
                }
                Label {
                    width: parent.width
                    secondary: true
                    text: {
                        const parts = []
                        if (page.head.privacy && page.head.owned)
                            parts.push(page.head.privacy === "PRIVATE" ? qsTr("Private") : page.head.privacy === "UNLISTED" ? qsTr("Unlisted") : qsTr("Public"))
                        if (page.head.year) parts.push(page.head.year)
                        if (page.head.trackCount) parts.push(page.head.trackCount === 1 ? qsTr("1 song") : qsTr("%1 songs").arg(page.head.trackCount))
                        if (page.head.durationLabel) parts.push(page.head.durationLabel)
                        return parts.join(" • ")
                    }
                }
                Label {
                    width: parent.width
                    visible: (page.head.description || "") !== ""
                    secondary: true
                    role: "caption"
                    wrapMode: Text.Wrap
                    maximumLineCount: 3
                    text: page.head.description || ""
                }
                Skeleton { visible: tracks.loading; width: 240; height: 16 }
                ErrorState {
                    visible: tracks.error !== "" && !tracks.loading
                    text: page.isAlbum ? qsTr("Couldn't load this album") : qsTr("Couldn't load this playlist")
                    detail: tracks.error
                    onRetry: tracks.reload()
                }
            }
        }

        // Actions (the in-playlist search is the title-bar field).
        Item {
            width: parent.width
            height: actions.height
            Row {
                id: actions
                spacing: Theme.spacing.m
                Button { text: qsTr("Play"); iconName: "play"; enabled: tracks.totalCount > 0; onClicked: tracks.playAt(0) }
                Button { text: qsTr("Shuffle"); iconName: "shuffle"; variant: "tonal"; enabled: tracks.totalCount > 0; onClicked: tracks.shuffleAll() }
                Button {
                    text: qsTr("Radio")
                    iconName: "radio"
                    variant: "tonal"
                    enabled: (page.head.playlistId || "") !== "" || page.kind === "liked"
                    onClicked: tracks.startRadio()
                }
                IconButton {
                    readonly property bool all: tracks.totalCount > 0 && tracks.downloadedCount === tracks.totalCount
                    iconName: all ? "downloaded" : "download"
                    active: all || tracks.downloading
                    enabled: tracks.totalCount > 0
                    toolTip: tracks.downloading ? qsTr("Downloading… %1 of %2 saved").arg(tracks.downloadedCount).arg(tracks.totalCount)
                           : all ? qsTr("Downloaded. Click to remove the download")
                           : tracks.downloadedCount > 0 ? qsTr("Download the rest (%1 of %2 saved)").arg(tracks.downloadedCount).arg(tracks.totalCount)
                           : EngineBridge.signedIn ? qsTr("Download for offline") : qsTr("Sign in to download")
                    onClicked: all ? tracks.removeDownload() : tracks.download()
                }
                Button {
                    visible: tracks.editable
                    text: page.editing ? qsTr("Done") : qsTr("Edit")
                    variant: page.editing ? "filled" : "text"
                    onClicked: page.editing = !page.editing
                }
                IconButton {
                    visible: tracks.editable && page.editing
                    iconName: "settings"
                    toolTip: qsTr("Rename and privacy")
                    onClicked: { nameField.text = page.head.title || ""; editDialog.open() }
                }
            }
        }

        // Background load of the rest of the list (ADR-0037).
        Column {
            id: loadAll
            objectName: "loadAllProgress"
            width: parent.width
            spacing: Theme.spacing.xs
            visible: tracks.loadingAll || tracks.loadAllError !== ""
            Label {
                width: parent.width
                secondary: true
                role: "caption"
                text: tracks.loadAllError !== ""
                      ? qsTr("Loaded %1 of %2 songs. The rest didn't load: %3").arg(tracks.loadedCount).arg(tracks.expectedCount).arg(tracks.loadAllError)
                      : qsTr("Loading all %1 songs… %2 so far").arg(tracks.expectedCount).arg(tracks.loadedCount)
            }
            Rectangle {
                visible: tracks.loadAllError === ""
                width: Math.min(parent.width, 320)
                height: 3
                radius: 2
                color: Theme.surfaceRaised
                Rectangle {
                    width: parent.width * Math.min(1, tracks.loadedCount / Math.max(1, tracks.expectedCount))
                    height: parent.height
                    radius: parent.radius
                    color: Theme.accent
                    Behavior on width { NumberAnimation { duration: Theme.motion.normal } }
                }
            }
            Button {
                visible: tracks.loadAllError !== ""
                variant: "text"
                text: qsTr("Try again")
                onClicked: tracks.retryLoadAll()
            }
        }

        // In-playlist search results (the field is in the title bar).
        Label {
            visible: page.searchText !== "" && !page.searchNoMatches
            secondary: true
            role: "caption"
            text: qsTr("%1 of %2 tracks").arg(tracks.count).arg(tracks.totalCount)
                  + (tracks.filterSource === "library" ? qsTr(" · from your synced library") : "")
                  + (tracks.loadingAll ? qsTr(" · still loading") : "")
        }
        Row {
            objectName: "noMatchesRow"
            visible: page.searchNoMatches
            spacing: Theme.spacing.s
            Label {
                anchors.verticalCenter: parent.verticalCenter
                secondary: true
                text: (page.isAlbum ? qsTr("No matches in this album") : qsTr("No matches in this playlist"))
                      + (tracks.loadingAll ? qsTr(" yet (still loading)") : "") + ":"
            }
            Button {
                objectName: "noMatchesGlobalSearch"
                anchors.verticalCenter: parent.verticalCenter
                variant: "text"
                iconName: "search"
                text: qsTr("Search YouTube Music for “%1”").arg(page.searchText)
                onClicked: page.globalSearchRequested(page.searchText)
            }
        }
        Label {
            visible: page.editing && tracks.filter.trim() !== ""
            role: "caption"
            color: Theme.danger
            text: qsTr("Clear the search to reorder tracks.")
        }
    }

    delegate: FocusScope {
        id: rowItem
        required property var model
        required property int index
        width: page.width - page.leftMargin - page.rightMargin
        height: trackRow.height
        focus: ListView.isCurrentItem
        TrackRow {
            id: trackRow
            rovingFocus: true
            focus: true
            onActiveFocusChanged: if (activeFocus) rowItem.ListView.view.currentIndex = rowItem.index
            width: parent.width - (page.editing ? editTools.width + Theme.spacing.s : 0)
            track: rowItem.model
            number: page.isAlbum ? rowItem.model.sourceIndex + 1 : -1
            showAlbum: !page.isAlbum
            current: PlayerBridge.hasTrack && PlayerBridge.track.videoId === rowItem.model.videoId
            onPlay: tracks.playAt(rowItem.index)
            onMenuRequested: (x, y) => page.trackMenu(tracks.get(rowItem.index), x, y)
            onArtistClicked: (id) => page.router.go("artist", { channelId: id })
            onAlbumClicked: (id) => page.router.go("album", { browseId: id })
        }
        Row {
            id: editTools
            visible: page.editing
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            readonly property bool canMove: tracks.filter.trim() === ""
            IconButton {
                iconName: "chevron-up"; iconSize: 18; width: 32; height: 32
                toolTip: qsTr("Move up")
                enabled: editTools.canMove && rowItem.index > 0
                onClicked: tracks.move(rowItem.index, rowItem.index - 1)
            }
            IconButton {
                iconName: "chevron-down"; iconSize: 18; width: 32; height: 32
                toolTip: qsTr("Move down")
                enabled: editTools.canMove && rowItem.index < tracks.count - 1
                onClicked: tracks.move(rowItem.index, rowItem.index + 1)
            }
            IconButton {
                iconName: "close"; iconSize: 18; width: 32; height: 32
                toolTip: qsTr("Remove from playlist")
                onClicked: tracks.removeAt(rowItem.index)
            }
        }
    }

    footer: Column {
        width: page.width - page.leftMargin - page.rightMargin
        topPadding: Theme.spacing.xxl
        spacing: Theme.spacing.xxl
        Repeater {
            model: page.head.moreShelves || []
            delegate: ShelfCarousel {
                required property var modelData
                width: parent.width
                shelf: modelData
                onCardOpened: (c) => page.router.openCard(c)
                onMoreClicked: (id) => page.router.openMore(id, modelData.moreBrowseParams, modelData.title)
            }
        }
    }

    Dialog {
        id: editDialog
        title: qsTr("Edit playlist")
        acceptText: qsTr("Save")
        Column {
            spacing: Theme.spacing.m
            Label { secondary: true; text: qsTr("Name") }
            TextField { id: nameField; width: 400; maximumLength: 150; placeholderText: qsTr("Playlist name"); onAccepted: editDialog.accept() }
            Label { secondary: true; text: qsTr("Who can see it") }
            Row {
                spacing: Theme.spacing.s
                Repeater {
                    model: [{ v: "PUBLIC", l: qsTr("Public") }, { v: "UNLISTED", l: qsTr("Unlisted") }, { v: "PRIVATE", l: qsTr("Private") }]
                    delegate: Chip {
                        required property var modelData
                        text: modelData.l
                        checkable: false
                        checked: (page.head.privacy || "") === modelData.v
                        onClicked: tracks.setPrivacy(modelData.v)
                    }
                }
            }
        }
        onAccepted: tracks.rename(nameField.text)
    }
}
