import QtQuick
import YtmDesktop

// A playlist or album on a phone (14.6, MOBILE_UX.md "Playlist / album"): a header with the
// artwork (it shrinks, fades and lags behind the scroll: a collapse with a parallax), the
// title, the owner and a meta line, then Play and Shuffle side by side, then the tracks. The
// top app bar takes the title once the header's title has scrolled away.
//
// A playlist of yours can be edited: the pencil opens edit mode (drag handles on every row,
// plus "Name and privacy"), a row swipes away with Undo at any time, and every edit has a
// TalkBack / keyboard alternative in the row's actions (Move up, Move down, Remove). A removal
// waits for the snackbar's Undo window before it reaches the model (ADR-0306): the row hides at
// once and the model is told when the snackbar goes, when the next edit starts, or when the
// page closes.
//
// Data: CollectionPageModel (the engine's cached-first pages). With the preview's fixtures it
// uses a stand-in of the same shape instead (ADR-0305).
MPage {
    id: page
    readonly property var props: route.props || {}
    readonly property string kind: route.page === "album" ? "album" : "playlist"
    readonly property string sourceId: kind === "album" ? (props.browseId || "") : String(props.playlistId || "").replace(/^VL/, "")
    /** CollectionPageModel's kind: liked songs is its own kind. */
    readonly property string modelKind: kind === "playlist" && sourceId === "LM" ? "liked" : kind
    readonly property var fixtures: demo ? demo.library || null : null
    /** The fixtures' stand-in (preview, tests), made once the shell has set the page up. */
    property var fake: null
    readonly property var src: fake ? fake : real
    readonly property var head: src.header || {}
    readonly property bool isAlbum: kind === "album" || head.kind === "album"
    readonly property bool canEdit: src.editable === true && String(src.filter || "") === ""
    property bool editing: false
    /** The row hidden while its removal waits for Undo ({key, title}), or null. */
    property var pendingRemoval: null
    readonly property string pendingKey: pendingRemoval ? pendingRemoval.key : ""

    title: head.title || props.title || ""
    headerShowsTitle: true
    headerCollapsed: list.contentY - list.originY > headerItemTitleBottom
    property real headerItemTitleBottom: 200
    flickable: list

    onReadyChanged: attach()
    onDemoChanged: attach()
    function attach() {
        if (!ready || fake || !fixtures)
            return
        fake = fixtures.makeCollection(page, kind, sourceId, props)
        fake.toast.connect(message => page.toast(message, "", null))
    }
    Component.onDestruction: commitRemoval()

    CollectionPageModel {
        id: real
        // Nothing loads until the shell has set the page up, and never in the preview.
        kind: page.ready && !page.fixtures ? page.modelKind : ""
        sourceId: page.ready && !page.fixtures ? page.sourceId : ""
        onToast: message => page.toast(message, "", null)
    }

    // --- Edits ---
    function keyOf(row) { return row ? String(row.setVideoId || "") + "|" + String(row.videoId || "") + "|" + String(row.sourceIndex) : "" }
    function rowOf(key) {
        for (let i = 0; i < src.count; ++i) {
            if (keyOf(src.get(i)) === key)
                return i
        }
        return -1
    }
    /** Hides row `at` and offers Undo; the model hears of it once the Undo window has passed. */
    function removeRow(at) {
        if (!canEdit)
            return
        commitRemoval()
        const row = src.get(at)
        if (!row || !row.videoId)
            return
        const key = keyOf(row)
        pendingRemoval = { key: key, title: row.title || "" }
        removalTimer.restart()
        page.toast(qsTr("Removed %1").arg(row.title || ""), qsTr("Undo"), () => page.undoRemoval(key))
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
        const key = pendingRemoval.key
        pendingRemoval = null
        removalTimer.stop()
        try {
            const at = rowOf(key)
            if (at >= 0)
                src.removeAt(at)
        } catch (e) {
            // The model went first (the page is being torn down): nothing left to tell.
        }
    }
    /** Moves a row; `spoken` (the TalkBack actions) confirms where it went in a snackbar. */
    function moveRow(from, to, spoken) {
        if (!canEdit || from === to || to < 0 || to >= src.count)
            return
        commitRemoval()
        const title = (src.get(from) || {}).title || ""
        src.move(from, to)
        if (spoken)
            page.toast(qsTr("%1 moved to position %2").arg(title).arg(to + 1), "", null)
    }
    // The snackbar's longest life (10 s with a screen reader) plus a margin: Undo is never offered
    // for a removal that has already gone through.
    Timer { id: removalTimer; interval: 10500; onTriggered: page.commitRemoval() }

    function cardOf() {
        return { kind: page.isAlbum ? "album" : "playlist", title: page.title, subtitle: page.head.owner || "",
                 browseId: page.isAlbum ? page.sourceId : "VL" + page.sourceId, playlistId: page.isAlbum ? (page.head.playlistId || "") : page.sourceId,
                 thumbnail: page.head.thumbnail || page.props.thumbnail || "" }
    }
    function openTrackMenu(at, anchor) {
        const t = src.get(at)
        if (!t)
            return
        if (canEdit)
            ItemMenus.openTrack(t, anchor, 0, 0, { remove: () => page.removeRow(at), removeText: qsTr("Remove from playlist") })
        else
            page.menuRequested(t, anchor)
    }

    DragReorder {
        id: reorder
        pitch: list.rowPitch
        count: page.src.count
        onMoveRequested: (from, to) => page.moveRow(from, to, false)
    }

    ListView {
        id: list
        objectName: "collectionList"
        anchors.fill: parent
        bottomMargin: page.bottomClearance
        model: page.src
        interactive: !reorder.dragging
        Accessible.role: Accessible.List
        Accessible.name: page.title
        /** Height of one track row (DragReorder needs one pitch; rows are all the same size). */
        property real rowPitch: MTokens.rowSong
        readonly property real scrolledBy: contentY - originY
        /** The user has scrolled this list (the header no longer pins it to the top). */
        property bool userScrolled: false
        onMovementStarted: userScrolled = true

        header: Item {
            id: headerColumn
            width: list.width
            height: (side ? Math.max(artBox.height, info.height) : artBox.height + spacing + info.height) + MTokens.space.m
            readonly property real spacing: MTokens.space.m
            /** Landscape: the artwork sits beside the title and actions, so Play is in view. */
            readonly property bool side: list.width >= 600 && list.width > list.height * 1.3
            readonly property real artSize: side ? Math.max(120, Math.min(240, list.height * 0.6, list.width * 0.3))
                                                 : Math.max(120, Math.min(240, list.width - 2 * page.sideMargin, page.height * 0.42))
            Component.onCompleted: page.headerItemTitleBottom = Qt.binding(() => info.y + titleText.y + titleText.height)
            // The header grows as the page loads (description, owner, edit row): stay at the top
            // until the user scrolls, instead of keeping the first layout's offset.
            onHeightChanged: if (!list.userScrolled) list.positionViewAtBeginning()

            // Artwork: lags behind the scroll (parallax), shrinks and fades as it goes.
            Item {
                id: artBox
                x: headerColumn.side ? page.sideMargin : 0
                width: headerColumn.side ? headerColumn.artSize : parent.width
                height: headerColumn.artSize + MTokens.space.s
                readonly property real progress: Theme.animationsEnabled ? Math.max(0, Math.min(1, list.scrolledBy / height)) : 0
                readonly property real stretch: Theme.animationsEnabled ? Math.max(0, -list.scrolledBy) : 0
                MArtwork {
                    objectName: "collectionArtwork"
                    width: headerColumn.artSize
                    height: width
                    x: (parent.width - width) / 2
                    y: MTokens.space.s + artBox.progress * height * 0.4
                    scale: (1 - 0.2 * artBox.progress) * (1 + artBox.stretch / 800)
                    opacity: 1 - 0.8 * artBox.progress
                    url: page.head.thumbnail || page.props.thumbnail || ""
                    tint: page.head.tint || page.props.tint || Theme.surfaceRaised
                    identity: page.title
                    iconName: "album"
                    radius: MTokens.radius.m
                }
            }
            // Title, owner, meta, description and actions: under the artwork, or beside it.
            Column {
                id: info
                readonly property bool side: headerColumn.side
                /** Side margin inside the column: none beside the artwork (the column is inset). */
                readonly property real margin: side ? 0 : page.sideMargin
                x: side ? artBox.x + artBox.width + MTokens.space.l : 0
                y: side ? MTokens.space.s : artBox.height + headerColumn.spacing
                width: side ? headerColumn.width - x - page.sideMargin : headerColumn.width
                spacing: MTokens.space.m
                MText {
                    id: titleText
                    objectName: "collectionTitle"
                    x: info.margin
                    width: parent.width - 2 * info.margin
                    role: "headlineSmall"
                    horizontalAlignment: info.side ? Text.AlignLeft : Text.AlignHCenter
                    text: page.title
                    wrapMode: Text.Wrap
                    maximumLineCount: 3
                    Accessible.role: Accessible.Heading
                    Accessible.name: text
                    Accessible.ignored: false
                }
                // The owner: an album's artist opens their page.
                Item {
                    id: ownerLine
                    readonly property string owner: page.head.owner || page.props.subtitle || ""
                    readonly property bool linked: String(page.head.ownerId || "").startsWith("UC")
                    width: parent.width
                    // The 48 dp button reaches into the column's spacing, so the line doesn't float.
                    height: owner === "" ? 0 : linked ? ownerButton.height - MTokens.space.m : ownerText.height
                    visible: owner !== ""
                    MButton {
                        id: ownerButton
                        objectName: "collectionOwner"
                        anchors.horizontalCenter: info.side ? undefined : parent.horizontalCenter
                        // Beside the artwork the label lines up with the title, not the button's edge.
                        x: info.side ? -MTokens.space.m : 0
                        y: -MTokens.space.m / 2
                        width: Math.min(implicitWidth, parent.width - 2 * info.margin)
                        visible: parent.linked && parent.owner !== ""
                        variant: "text"
                        text: parent.owner
                        Accessible.name: qsTr("Artist: %1").arg(parent.owner)
                        onClicked: page.nav.go("artist", { channelId: page.head.ownerId, title: parent.owner })
                    }
                    MText {
                        id: ownerText
                        x: info.margin
                        width: parent.width - 2 * info.margin
                        visible: !parent.linked && parent.owner !== ""
                        role: "titleSmall"
                        horizontalAlignment: info.side ? Text.AlignLeft : Text.AlignHCenter
                        text: parent.owner
                        wrapMode: Text.Wrap
                        maximumLineCount: 2
                    }
                }
                MText {
                    objectName: "collectionMeta"
                    x: info.margin
                    width: parent.width - 2 * info.margin
                    secondary: true
                    horizontalAlignment: info.side ? Text.AlignLeft : Text.AlignHCenter
                    wrapMode: Text.Wrap
                    visible: text !== ""
                    text: {
                        const h = page.head
                        const privacy = { PRIVATE: qsTr("Private"), UNLISTED: qsTr("Unlisted"), PUBLIC: qsTr("Public") }[h.privacy || ""] || ""
                        const count = h.trackCount > 0 ? (h.trackCount === 1 ? qsTr("1 song") : qsTr("%1 songs").arg(h.trackCount)) : ""
                        return [h.typeLabel || "", h.year || "", count, h.durationLabel || "", h.owned ? privacy : ""].filter(s => s !== "").join(" • ")
                    }
                }
                // Description: three lines, More expands it.
                Column {
                    x: info.margin
                    width: parent.width - 2 * info.margin
                    visible: (page.head.description || "") !== ""
                    property bool expanded: false
                    MText {
                        id: description
                        objectName: "collectionDescription"
                        width: parent.width
                        secondary: true
                        text: page.head.description || ""
                        wrapMode: Text.Wrap
                        maximumLineCount: parent.expanded ? 1000 : 3
                        elide: Text.ElideRight
                    }
                    MButton {
                        visible: description.truncated || parent.expanded
                        variant: "text"
                        text: parent.expanded ? qsTr("Less") : qsTr("More")
                        Accessible.name: parent.expanded ? qsTr("Show less of the description") : qsTr("Show the whole description")
                        onClicked: parent.expanded = !parent.expanded
                    }
                }
                // Play and Shuffle side by side, or stacked when big fonts make them too wide.
                Grid {
                    id: actions
                    anchors.horizontalCenter: info.side ? undefined : parent.horizontalCenter
                    spacing: MTokens.space.s
                    readonly property real room: parent.width - 2 * info.margin
                    readonly property real half: (room - spacing) / 2
                    readonly property bool sideBySide: Math.max(playButton.implicitWidth, shuffleButton.implicitWidth) <= half
                    columns: sideBySide ? 2 : 1
                    MButton {
                        id: playButton
                        objectName: "collectionPlay"
                        width: actions.sideBySide ? actions.half : actions.room
                        iconName: "play"
                        text: qsTr("Play")
                        enabled: page.src.count > 0
                        Accessible.name: qsTr("Play %1").arg(page.title)
                        onClicked: page.src.playAt(0)
                    }
                    MButton {
                        id: shuffleButton
                        objectName: "collectionShuffle"
                        width: actions.sideBySide ? actions.half : actions.room
                        variant: "tonal"
                        iconName: "shuffle"
                        text: qsTr("Shuffle")
                        enabled: page.src.count > 0
                        Accessible.name: qsTr("Shuffle %1").arg(page.title)
                        onClicked: page.src.shuffleAll()
                    }
                }
                // Secondary actions: download, radio, edit (yours), more.
                Row {
                    anchors.horizontalCenter: info.side ? undefined : parent.horizontalCenter
                    spacing: MTokens.space.s
                    readonly property bool allDownloaded: page.src.count > 0 && page.src.downloadedCount >= page.src.count
                    MIconButton {
                        objectName: "collectionDownload"
                        iconName: parent.allDownloaded ? "downloaded" : "download"
                        selected: parent.allDownloaded || page.src.downloading === true
                        text: parent.allDownloaded ? qsTr("Remove download") : page.src.downloading ? qsTr("Downloading") : qsTr("Download")
                        onClicked: parent.allDownloaded ? page.src.removeDownload() : page.src.download()
                    }
                    MIconButton {
                        objectName: "collectionRadio"
                        iconName: "radio"
                        text: qsTr("Start radio")
                        enabled: page.src.count > 0
                        onClicked: page.src.startRadio()
                    }
                    MIconButton {
                        objectName: "collectionEdit"
                        visible: page.src.editable === true
                        iconName: page.editing ? "check" : "edit"
                        selected: page.editing
                        text: page.editing ? qsTr("Done editing") : qsTr("Edit playlist")
                        onClicked: {
                            page.commitRemoval()
                            page.editing = !page.editing
                        }
                    }
                    MIconButton {
                        id: headerMore
                        objectName: "collectionMore"
                        iconName: "more"
                        text: qsTr("More options for %1").arg(page.title)
                        onClicked: page.menuRequested(page.cardOf(), headerMore)
                    }
                }
                // Edit mode: name and privacy, and how to reorder.
                Column {
                    x: info.margin
                    width: parent.width - 2 * info.margin
                    visible: page.editing
                    spacing: MTokens.space.s
                    MButton {
                        id: renameButton
                        objectName: "collectionRename"
                        anchors.horizontalCenter: info.side ? undefined : parent.horizontalCenter
                        variant: "outlined"
                        iconName: "edit"
                        text: qsTr("Name and privacy")
                        onClicked: editSheet.openFor(renameButton)
                    }
                    MText {
                        width: parent.width
                        role: "caption"
                        secondary: true
                        horizontalAlignment: info.side ? Text.AlignLeft : Text.AlignHCenter
                        wrapMode: Text.Wrap
                        text: page.canEdit ? qsTr("Drag the handles to reorder. Swipe a song left to remove it.")
                                           : qsTr("Clear the filter to reorder.")
                    }
                }
                // Loading the rest of a long playlist.
                Row {
                    anchors.horizontalCenter: info.side ? undefined : parent.horizontalCenter
                    visible: page.src.loadingAll === true || (page.src.loadAllError || "") !== ""
                    spacing: MTokens.space.s
                    Spinner { size: 18; running: parent.visible && page.src.loadingAll === true; visible: running; anchors.verticalCenter: parent.verticalCenter }
                    MText {
                        anchors.verticalCenter: parent.verticalCenter
                        width: Math.min(implicitWidth, info.width - 2 * info.margin - 120)
                        role: "caption"
                        secondary: true
                        wrapMode: Text.Wrap
                        text: (page.src.loadAllError || "") !== "" ? qsTr("Some songs didn't load.")
                              : qsTr("Loading songs: %1 of %2").arg(page.src.loadedCount).arg(page.src.expectedCount)
                    }
                    MButton {
                        visible: (page.src.loadAllError || "") !== ""
                        variant: "text"
                        text: qsTr("Retry")
                        onClicked: page.src.retryLoadAll()
                    }
                }
            }
        }

        delegate: MSwipeRow {
            id: swipe
            required property int index
            required property var model
            readonly property string key: page.keyOf(model)
            readonly property bool pendingRemoval: page.pendingKey !== "" && key === page.pendingKey
            readonly property bool current: model.videoId !== "" && model.videoId === PlayerBridge.videoId
            width: list.width
            height: pendingRemoval ? 0 : row.height
            visible: !pendingRemoval
            opacity: reorder.isDragged(index) ? 0 : 1
            swipeEnabled: page.canEdit && !reorder.dragging
            removeText: qsTr("Remove from playlist")
            a11yActions: row.a11yActions
            transform: Translate {
                y: reorder.offsetFor(swipe.index)
                Behavior on y { enabled: reorder.dragging; NumberAnimation { duration: Theme.motion.list } }
            }
            onRemoveRequested: page.removeRow(index)
            onPendingRemovalChanged: if (!pendingRemoval) reset()
            onHeightChanged: if (index === 0 && height > 0) list.rowPitch = height

            MListRow {
                id: row
                objectName: "collectionRow_" + swipe.index
                width: swipe.width
                size: "song"
                kindLabel: qsTr("Song")
                leading: page.isAlbum ? "text" : "artwork"
                leadingText: String((swipe.model.sourceIndex >= 0 ? swipe.model.sourceIndex : swipe.index) + 1)
                title: swipe.model.title || ""
                subtitle: (swipe.model.explicit ? qsTr("Explicit") + " • " : "") + (swipe.model.artistsText || "")
                artworkUrl: swipe.model.thumbnail || ""
                artworkTint: swipe.model.tint || Theme.surfaceRaised
                trailingText: page.editing ? "" : (swipe.model.durationLabel || "")
                dimmed: swipe.model.playable === false
                Accessible.description: [swipe.current ? qsTr("Now playing") : "", swipe.model.downloaded ? qsTr("Downloaded") : ""].filter(s => s !== "").join(", ")
                a11yActions: {
                    const actions = []
                    if (page.canEdit) {
                        if (swipe.index > 0)
                            actions.push({ name: qsTr("Move up"), run: () => page.moveRow(swipe.index, swipe.index - 1, true) })
                        if (swipe.index < page.src.count - 1)
                            actions.push({ name: qsTr("Move down"), run: () => page.moveRow(swipe.index, swipe.index + 1, true) })
                        actions.push({ name: qsTr("Remove from playlist"), run: () => swipe.remove() })
                    }
                    actions.push({ name: qsTr("More options"), run: () => page.openTrackMenu(swipe.index, row) })
                    return actions
                }
                trailing: Component {
                    Row {
                        Icon {
                            visible: swipe.current
                            anchors.verticalCenter: parent.verticalCenter
                            name: "visualizer"
                            size: 20
                            color: Theme.accent
                        }
                        Icon {
                            visible: swipe.model.downloaded === true && !page.editing
                            anchors.verticalCenter: parent.verticalCenter
                            name: "downloaded"
                            size: 16
                            color: Theme.textSecondary
                        }
                        // The drag handle (edit mode): 48 dp, press and drag.
                        Item {
                            id: handle
                            objectName: "dragHandle"
                            visible: page.editing && page.canEdit
                            width: visible ? MTokens.touchTarget : 0
                            height: MTokens.touchTarget
                            anchors.verticalCenter: parent.verticalCenter
                            Accessible.ignored: true // TalkBack: Move up / Move down in the row's actions
                            Icon { anchors.centerIn: parent; name: "drag"; size: MTokens.icon; color: Theme.textSecondary }
                            DragHandler {
                                id: handleDrag
                                target: null
                                xAxis.enabled: false
                                dragThreshold: 0
                                onActiveChanged: {
                                    if (active) {
                                        page.commitRemoval()
                                        MobilePlatform.haptic("longPress")
                                        reorder.begin(swipe.index, handle.mapToItem(list.contentItem, centroid.pressPosition.x, centroid.pressPosition.y).y)
                                    } else if (reorder.dragging) {
                                        reorder.finish()
                                    }
                                }
                                onCentroidChanged: if (active) reorder.update(handle.mapToItem(list.contentItem, centroid.position.x, centroid.position.y).y)
                            }
                        }
                    }
                }
                showMore: !page.editing
                onClicked: page.src.playAt(swipe.index)
                onMoreRequested: anchor => page.openTrackMenu(swipe.index, anchor)
            }
        }

        footer: Column {
            width: list.width
            topPadding: MTokens.space.s
            spacing: MTokens.space.l
            MSkeletonRows {
                width: parent.width
                visible: page.src.loading && page.src.count === 0
                count: 6
                sideMargin: page.sideMargin
            }
            MEmptyState {
                objectName: "collectionError"
                width: parent.width
                visible: !page.src.loading && page.src.count === 0 && (page.src.error || "") !== ""
                error: true
                iconName: "warning"
                title: qsTr("Couldn't load this")
                body: page.src.error || ""
                actionText: qsTr("Retry")
                onActionClicked: page.src.reload()
            }
            MEmptyState {
                width: parent.width
                visible: !page.src.loading && page.src.count === 0 && (page.src.error || "") === "" && page.ready
                iconName: page.isAlbum ? "album" : "playlist-add"
                title: qsTr("No songs here yet")
                body: page.src.editable ? qsTr("Add songs from their ⋮ menu: Add to playlist.") : ""
            }
            Repeater {
                model: page.head.moreShelves || []
                delegate: MShelf {
                    required property var modelData
                    width: list.width
                    title: modelData.title || ""
                    items: modelData.cards || []
                    sideMargin: page.sideMargin
                    showMore: (modelData.moreBrowseId || "") !== ""
                    onMoreClicked: page.nav.openMore(modelData.moreBrowseId, modelData.moreBrowseParams || "", modelData.title || "")
                    onCardClicked: card => page.nav.openCard(card)
                    onCardMenu: (card, anchor) => page.menuRequested(card, anchor)
                }
            }
        }

        // Scroll while a dragged row nears the top or bottom edge.
        Timer {
            interval: 16
            repeat: true
            running: reorder.ghostVisible
            property real lastY: 0
            onTriggered: {
                const ghostTop = reorder.ghostY - list.contentY
                const edge = MTokens.touchTarget
                let step = 0
                if (ghostTop < edge && list.contentY > list.originY)
                    step = -8
                else if (ghostTop + list.rowPitch > list.height - list.bottomMargin - edge && list.contentY < list.contentHeight + list.originY - list.height + list.bottomMargin)
                    step = 8
                if (step === 0)
                    return
                list.contentY += step
                reorder.update(reorder.ghostY + reorder.grabOffset + step)
            }
        }
        // The dragged row's ghost.
        Rectangle {
            parent: list.contentItem
            visible: reorder.ghostVisible
            y: reorder.ghostY
            width: list.width
            height: list.rowPitch
            z: 10
            color: Theme.surfaceRaised
            radius: MTokens.radius.s
            border.width: 1
            border.color: Theme.hairline
            Accessible.ignored: true
            MText {
                anchors.left: parent.left
                anchors.leftMargin: MTokens.space.l
                anchors.right: parent.right
                anchors.rightMargin: MTokens.touchTarget
                anchors.verticalCenter: parent.verticalCenter
                role: "titleSmall"
                elide: Text.ElideRight
                text: reorder.from >= 0 && page.src.get(reorder.from) ? page.src.get(reorder.from).title : ""
            }
            Icon {
                anchors.right: parent.right
                anchors.rightMargin: (MTokens.touchTarget - MTokens.icon) / 2
                anchors.verticalCenter: parent.verticalCenter
                name: "drag"
                size: MTokens.icon
                color: Theme.accent
            }
        }
    }

    MPullToRefresh {
        id: refresher
        target: list
        onRefreshRequested: page.src.reload()
    }
    // The spinner stays while the model reloads.
    Timer {
        interval: 400
        repeat: true
        running: refresher.refreshing
        onTriggered: if (!page.src.loading) refresher.refreshing = false
    }

    MPlaylistEditSheet {
        id: editSheet
        objectName: "playlistEditSheet"
        host: page
        model: page.src
    }
}
