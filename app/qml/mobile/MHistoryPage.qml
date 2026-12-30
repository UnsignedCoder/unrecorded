import QtQuick
import YtmDesktop

// History and stats (14.6.6): what you played, newest first, grouped by day (the desktop's 7.10
// HistoryModel: the local listening history, so it works signed out and offline). Above the list,
// this year's numbers from Liner Notes (minutes, top artist, longest streak) and the way into
// Liner Notes. A row plays the history from there; ⋮ or a long-press opens the context sheet.
// Swiping a row away removes that play, with Undo: the delete waits until the snackbar goes, so
// Undo never has to recreate a deleted play. Clear all asks first. Loading shows skeleton rows,
// a failure the retry pattern (MErrorState, 14.6.8).
//
// `route.props.fixture` (tests, the preview) replaces the model with one of the same shape:
// count, get(i), loading, error, importState, importedCount, reload(), remove(i), clearAll(),
// playAt(i), and `route.props.stats` replaces the Liner Notes cards.
MPage {
    id: page
    readonly property var props: route.props || {}
    title: props.title || qsTr("History")
    flickable: list

    signal confirmRequested(var request)

    readonly property var history: props.fixture || ownModel.item
    readonly property var statCards: (props.stats || (notes.error === "" ? notes.cards : []))
        .filter(c => c.kind === "minutes" || c.kind === "top_artist" || c.kind === "streak")
    /** The play swiped away and waiting for its snackbar to go (one at a time). */
    property string pendingId: ""
    property var commitPending: null

    Loader {
        id: ownModel
        active: !page.props.fixture
        sourceComponent: HistoryModel {
            onDeleted: (ok, message) => { if (!ok) page.toast(message, "", null) }
            onImportFinished: (ok, message) => page.toast(message, "", null)
        }
    }
    LinerNotesModel {
        id: notes
        Component.onCompleted: if (!page.props.stats) load(0)
    }

    function indexOfId(id) {
        for (let i = 0; i < history.count; ++i) {
            if (history.get(i).instanceId === id)
                return i
        }
        return -1
    }
    /** Hides the row now; deletes it when the snackbar goes without Undo. */
    function removeLater(index) {
        const row = history.get(index)
        if (!row || !row.instanceId)
            return
        if (commitPending)
            commitPending() // the previous one goes for good
        const id = row.instanceId
        const model = history
        let done = false
        const commit = () => {
            if (done)
                return
            done = true
            if (page.pendingId === id) {
                page.pendingId = ""
                page.commitPending = null
            }
            for (let i = 0; i < model.count; ++i) {
                if (model.get(i).instanceId === id) {
                    model.remove(i)
                    return
                }
            }
        }
        const undo = () => {
            done = true
            if (page.pendingId === id) {
                page.pendingId = ""
                page.commitPending = null
            }
        }
        pendingId = id
        commitPending = commit
        page.toast(qsTr("Removed %1 from history").arg(row.title), qsTr("Undo"), { run: undo, dismissed: commit })
    }
    // Leaving the page commits a removal still waiting (the snackbar may outlive the page).
    Component.onDestruction: if (commitPending) commitPending()

    function askClearAll() {
        page.confirmRequested({
            title: qsTr("Clear all listening history?"),
            body: qsTr("Every play is deleted from this phone, and Liner Notes start again from nothing. Your library and downloads stay."),
            acceptText: qsTr("Clear"),
            destructive: true,
            onAccepted: () => {
                page.pendingId = ""
                page.commitPending = null
                page.history.clearAll()
                page.toast(qsTr("Listening history cleared"), "", null)
            }
        })
    }

    ListView {
        id: list
        objectName: "historyList"
        anchors.fill: parent
        visible: page.history !== null && page.history !== undefined && (page.history.count > 0 || page.history.loading)
        model: page.history && !page.history.loading ? page.history : null
        boundsBehavior: Flickable.StopAtBounds
        header: Column {
            width: list.width
            StatsStrip {}
            Item {
                width: parent.width
                height: clearButton.height + MTokens.space.s
                visible: page.history && page.history.count > 0
                MButton {
                    id: clearButton
                    objectName: "historyClearAll"
                    x: page.sideMargin
                    variant: "tonal"
                    iconName: "close"
                    text: qsTr("Clear all")
                    onClicked: page.askClearAll()
                }
            }
            MListRow {
                objectName: "historyImport"
                visible: page.history && page.history.importState !== undefined && page.history.importState !== "unavailable"
                         && page.history.importState !== "done" && EngineBridge.signedIn
                width: parent.width
                size: "twoLine"
                leading: "icon"
                iconName: "download"
                showMore: false
                leftPadding: page.sideMargin
                rightPadding: page.sideMargin
                enabled: page.history && page.history.importState !== "running"
                title: page.history && page.history.importState === "interrupted" ? qsTr("Finish importing YouTube Music history") : qsTr("Import YouTube Music history")
                subtitle: page.history && page.history.importState === "running" ? qsTr("Importing…") : qsTr("One time. Kept apart and not counted in stats.")
                onClicked: page.history.importFromYouTube()
            }
            // Loading: skeleton rows in the list's own shape (no spinner).
            Repeater {
                model: page.history && page.history.loading ? 8 : 0
                delegate: Item {
                    width: list.width
                    height: MTokens.rowSong
                    Accessible.ignored: true
                    Skeleton { x: page.sideMargin; anchors.verticalCenter: parent.verticalCenter; width: MTokens.miniArtwork; height: width; radius: MTokens.radius.xs }
                    Skeleton { x: page.sideMargin + MTokens.miniArtwork + MTokens.space.l; y: parent.height / 2 - 14; width: parent.width * 0.45; height: 12 }
                    Skeleton { x: page.sideMargin + MTokens.miniArtwork + MTokens.space.l; y: parent.height / 2 + 4; width: parent.width * 0.3; height: 10 }
                }
            }
        }
        footer: Item { width: 1; height: page.bottomClearance }
        section.property: "dayLabel"
        section.delegate: MSettingsHeader {
            required property string section
            width: list.width
            sideMargin: page.sideMargin
            text: section
            color: Theme.textSecondary
        }
        delegate: MSwipeRow {
            id: swipe
            required property int index
            required property var model
            readonly property bool pending: page.pendingId !== "" && model.instanceId === page.pendingId
            width: list.width
            height: pending ? 0 : implicitHeight
            visible: !pending
            removeText: qsTr("Remove from history")
            onRemoveRequested: page.removeLater(index)
            onPendingChanged: if (!pending) reset()
            MListRow {
                objectName: "historyRow_" + swipe.index
                width: swipe.width
                size: "song"
                title: swipe.model.title || ""
                subtitle: swipe.model.artistsText || ""
                trailingText: swipe.model.timeLabel || ""
                artworkUrl: swipe.model.thumbnail || ""
                dimmed: swipe.model.playable === false
                leftPadding: page.sideMargin
                a11yActions: [
                    { name: qsTr("More options"), run: () => page.menuRequested(page.history.get(swipe.index), null) },
                    { name: qsTr("Remove from history"), run: () => swipe.remove() }
                ]
                onClicked: page.history.playAt(swipe.index)
                onMoreRequested: anchor => page.menuRequested(page.history.get(swipe.index), anchor)
            }
        }
    }

    // Empty, or the history couldn't be read.
    Flickable {
        anchors.fill: parent
        visible: !list.visible
        contentWidth: width
        contentHeight: Math.max(height, empty.height + stats.height + 2 * MTokens.space.xxl)
        boundsBehavior: Flickable.StopAtBounds
        StatsStrip { id: stats; width: parent.width }
        Item {
            anchors.top: stats.bottom
            anchors.bottom: parent.bottom
            width: parent.width
            MErrorState {
                id: empty
                objectName: "historyError"
                anchors.centerIn: parent
                visible: page.history && page.history.error !== ""
                text: qsTr("History isn't available")
                detail: page.history ? page.history.error : ""
                onRetry: page.history.reload()
            }
            Column {
                objectName: "historyEmpty"
                anchors.centerIn: parent
                visible: !empty.visible
                width: Math.min(parent.width - 2 * MTokens.space.xl, 420)
                spacing: MTokens.space.s
                Icon { anchors.horizontalCenter: parent.horizontalCenter; name: "history"; size: 32; color: Theme.textSecondary }
                MText {
                    width: parent.width
                    horizontalAlignment: Text.AlignHCenter
                    role: "titleSmall"
                    text: qsTr("Nothing played yet")
                    wrapMode: Text.Wrap
                    Accessible.role: Accessible.StaticText
                    Accessible.name: text + ". " + emptyBody.text
                    Accessible.ignored: false
                }
                MText {
                    id: emptyBody
                    width: parent.width
                    horizontalAlignment: Text.AlignHCenter
                    role: "body"
                    secondary: true
                    text: qsTr("Songs you play show up here, grouped by day.")
                    wrapMode: Text.Wrap
                }
            }
        }
    }

    /** This year's numbers and the way into Liner Notes. */
    component StatsStrip: Column {
        objectName: "historyStats"
        width: list.width
        visible: page.statCards.length > 0
        height: visible ? implicitHeight : 0
        spacing: MTokens.space.s
        topPadding: MTokens.space.s
        bottomPadding: MTokens.space.s
        Flow {
            x: page.sideMargin
            width: parent.width - 2 * page.sideMargin
            spacing: MTokens.space.s
            Repeater {
                model: page.statCards
                delegate: Rectangle {
                    required property var modelData
                    readonly property int perRow: Math.min(3, Math.max(1, Math.floor((parent.width + MTokens.space.s) / (140 + MTokens.space.s))))
                    width: (parent.width - (perRow - 1) * MTokens.space.s) / perRow
                    height: tile.implicitHeight + 2 * MTokens.space.m
                    radius: MTokens.radius.m
                    color: Theme.surfaceRaised
                    Accessible.role: Accessible.StaticText
                    Accessible.name: modelData.eyebrow + ": " + modelData.headline
                    Column {
                        id: tile
                        x: MTokens.space.m
                        y: MTokens.space.m
                        width: parent.width - 2 * MTokens.space.m
                        MText { width: parent.width; role: "caption"; secondary: true; text: modelData.eyebrow; wrapMode: Text.Wrap }
                        MText { width: parent.width; role: "titleSmall"; text: modelData.headline; wrapMode: Text.Wrap; maximumLineCount: 3 }
                    }
                }
            }
        }
        MButton {
            objectName: "historyLinerNotes"
            x: page.sideMargin
            variant: "text"
            iconName: "liner-notes"
            text: qsTr("Your Liner Notes")
            onClicked: page.nav.go("liner", { title: qsTr("Liner Notes") })
        }
    }
}
