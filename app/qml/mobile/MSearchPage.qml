import QtQuick
import YtmDesktop

// Search (14.6.2, ADR-0302). The field stays pinned at the top, within reach of the keyboard.
//   - empty field: recent searches (tap to search again; swipe, the X or TalkBack's action to
//     remove one, Undo in the snackbar; Clear all), then Explore below them (ADR-0262: Explore
//     lives inside Search on the phone): New releases, Charts and Moods & genres, mood tiles,
//     new albums and trending songs, cached first like Home
//   - typing: suggestions (matching recents first, then YouTube Music's), songs already in the
//     library, and live results below them once the text has rested for `liveDelay` ms
//   - Enter (the keyboard's Search key) or a suggestion: search now, remember it as a recent
//     search, hide the keyboard. Scrolling the results also hides the keyboard
//   - results: filter chips (All, Songs, Videos, Albums, Artists, playlists), the top result,
//     then the shelves; a song shelf's "Show all" picks its chip
//   - the X clears the field and keeps the keyboard up; Back clears a search before it leaves
MPage {
    id: page
    title: qsTr("Search")
    flickable: showingResults ? results.list : explore.list

    /** How long typing must pause before the results follow it (ms). */
    property int liveDelay: 600
    /** Live results need this many characters (Enter searches any length). */
    property int liveMinLength: 2
    /** The query the results are for ("" = none yet). */
    property string query: ""
    /** The selected filter chip's label ("" = All). */
    property string activeChip: ""
    /** At most this many recent searches on the empty page. */
    property int recentLimit: 8

    readonly property string typed: field.displayText.trim()
    readonly property bool showingResults: field.displayText !== ""
    readonly property bool suggesting: field.editing && typed !== ""
    readonly property alias field: field
    readonly property alias results: resultsModel
    readonly property alias explore: exploreModel
    readonly property alias suggestions: suggest
    readonly property alias resultsView: results
    readonly property alias exploreView: explore
    property var a11yActions: showingResults ? [] : explore.a11yActions

    SearchSuggestionsModel { id: suggest }
    ShelfPageModel { id: resultsModel }
    ShelfPageModel { id: exploreModel; browseId: "FEmusic_explore" }

    /** Searches now: Enter, a suggestion, a recent search. */
    function submit(text) {
        const q = String(text || "").trim()
        if (q === "")
            return
        if (field.text !== q)
            field.text = q
        suggest.query = q
        suggest.addRecent(q)
        field.done()
        run(q)
    }
    /** Shows results for `q` (no recent-search entry: live results while typing). */
    function run(q) {
        liveTimer.stop()
        if (q === query && resultsModel.error === "")
            return
        query = q
        activeChip = ""
        resultsModel.search(q, "")
        results.list.positionViewAtBeginning()
    }
    function filterBy(label, params) {
        if (query === "" || label === activeChip)
            return
        activeChip = label
        resultsModel.search(query, params)
        results.list.positionViewAtBeginning()
    }
    /** "Show all" on a results shelf: its chip, when there is one. */
    function showAll(title) {
        const chip = resultsModel.chips.find(c => c.label === title)
        if (chip)
            filterBy(chip.label, chip.params)
        else
            toast(qsTr("Nothing more to show"), "", null)
    }
    function clear() {
        liveTimer.stop()
        field.text = ""
        query = ""
        activeChip = ""
        suggest.query = ""
    }
    /** Back: a search is cleared first (the keyboard goes with it). */
    function handleBack() {
        if (field.text === "" && query === "")
            return false
        clear()
        field.done()
        return true
    }

    // --- Recent searches: remove with Undo ---
    /** Puts back an exact list of recent searches (newest first). */
    function restoreRecent(list) {
        suggest.clearRecent()
        for (let i = list.length - 1; i >= 0; --i)
            suggest.addRecent(list[i])
    }
    function removeRecent(text) {
        const before = suggest.recent.slice()
        suggest.removeRecent(text)
        toast(qsTr("Removed \u201c%1\u201d from recent searches").arg(text), qsTr("Undo"), () => page.restoreRecent(before))
    }
    function clearRecent() {
        const before = suggest.recent.slice()
        if (before.length === 0)
            return
        suggest.clearRecent()
        toast(qsTr("Cleared recent searches"), qsTr("Undo"), () => page.restoreRecent(before))
    }

    Timer {
        id: liveTimer
        objectName: "liveSearchTimer"
        interval: page.liveDelay
        onTriggered: if (page.typed.length >= page.liveMinLength) page.run(page.typed)
    }
    Connections {
        target: field
        function onDisplayTextChanged() {
            suggest.query = page.typed
            if (page.typed.length >= page.liveMinLength && page.typed !== page.query)
                liveTimer.restart()
            else
                liveTimer.stop()
            if (field.displayText === "") { // emptied by hand: back to recent searches and Explore
                page.query = ""
                page.activeChip = ""
            }
        }
    }

    Component.onCompleted: {
        const q = route.props && route.props.query ? String(route.props.query) : ""
        if (q !== "")
            submit(q)
    }

    Accessible.role: Accessible.Pane
    Accessible.name: title

    // --- The pinned field ---
    Rectangle {
        id: fieldBar
        z: 2
        width: parent.width
        height: field.height + MTokens.space.s + MTokens.space.m
        color: Theme.background
        MSearchField {
            id: field
            objectName: "searchField"
            x: page.sideMargin
            y: MTokens.space.s
            width: parent.width - 2 * page.sideMargin
            onAccepted: text => page.submit(text)
            onCleared: page.clear()
        }
        // A hairline once the content scrolls under the field.
        Rectangle {
            anchors.bottom: parent.bottom
            width: parent.width
            height: 1
            color: Theme.divider
            visible: page.scrolled
        }
    }

    // --- Empty field: recent searches, then Explore ---
    MShelvesView {
        id: explore
        objectName: "exploreShelves"
        anchors.top: fieldBar.bottom
        anchors.bottom: parent.bottom
        width: parent.width
        visible: !page.showingResults
        source: exploreModel
        sideMargin: page.sideMargin
        sizeClass: page.sizeClass
        bottomClearance: page.bottomClearance
        lead: exploreLead
        onOpenCard: card => page.openCard(card)
        onPlayTracks: (tracks, index, context) => page.playRequested(tracks, index, context)
        onMenu: (item, anchor) => page.menuRequested(item, anchor)
        onMoreClicked: (id, params, title) => {
            if (!page.nav.openMore(id, params, title))
                page.toast(qsTr("Nothing to open here yet"), "", null)
        }
    }
    Component {
        id: exploreLead
        Column {
            spacing: MTokens.space.s
            Column {
                objectName: "recentSearches"
                width: parent.width
                visible: suggest.recent.length > 0
                Item {
                    width: parent.width
                    height: Math.max(MTokens.touchTarget, recentHeading.implicitHeight)
                    MText {
                        id: recentHeading
                        anchors.left: parent.left
                        anchors.leftMargin: page.sideMargin
                        anchors.right: clearAll.left
                        anchors.verticalCenter: parent.verticalCenter
                        role: "titleSmall"
                        text: qsTr("Recent searches")
                        wrapMode: Text.Wrap
                        Accessible.role: Accessible.Heading
                        Accessible.name: text
                        Accessible.ignored: false
                    }
                    MButton {
                        id: clearAll
                        objectName: "recentClearAll"
                        anchors.right: parent.right
                        anchors.rightMargin: page.sideMargin - MTokens.space.m
                        anchors.verticalCenter: parent.verticalCenter
                        variant: "text"
                        text: qsTr("Clear all")
                        Accessible.name: qsTr("Clear all recent searches")
                        onClicked: page.clearRecent()
                    }
                }
                Repeater {
                    model: suggest.recent.slice(0, page.recentLimit)
                    delegate: MSwipeRow {
                        id: swipe
                        required property string modelData
                        objectName: "recentRow"
                        width: page.width
                        removeText: qsTr("Remove")
                        a11yActions: [{ name: qsTr("Remove from recent searches"), run: () => swipe.remove() }]
                        onRemoveRequested: page.removeRecent(modelData)
                        MListRow {
                            width: swipe.width
                            leftPadding: page.sideMargin
                            size: "oneLine"
                            iconName: "history"
                            kindLabel: qsTr("Recent search")
                            title: swipe.modelData
                            showMore: false
                            rightPadding: MTokens.space.xs
                            onClicked: page.submit(swipe.modelData)
                            trailing: Component {
                                MIconButton {
                                    objectName: "recentRemove"
                                    iconName: "close"
                                    iconColor: Theme.textSecondary
                                    text: qsTr("Remove \u201c%1\u201d from recent searches").arg(swipe.modelData)
                                    onClicked: swipe.remove()
                                }
                            }
                        }
                    }
                }
            }
            MText {
                objectName: "exploreHeading"
                x: page.sideMargin
                width: parent.width - 2 * page.sideMargin
                topPadding: suggest.recent.length > 0 ? MTokens.space.m : 0
                role: "title"
                text: qsTr("Explore")
                Accessible.role: Accessible.Heading
                Accessible.name: text
                Accessible.ignored: false
            }
        }
    }

    // --- Typing and results ---
    MShelvesView {
        id: results
        objectName: "resultsShelves"
        anchors.top: fieldBar.bottom
        anchors.bottom: parent.bottom
        width: parent.width
        visible: page.showingResults
        source: resultsModel
        idle: page.query === ""
        refreshable: false
        mode: page.activeChip === "" ? "results" : "filtered"
        sideMargin: page.sideMargin
        sizeClass: page.sizeClass
        bottomClearance: page.bottomClearance
        lead: resultsLead
        onOpenCard: card => page.openCard(card)
        onPlayTracks: (tracks, index, context) => page.playRequested(tracks, index, qsTr("Search: %1").arg(page.query))
        onMenu: (item, anchor) => page.menuRequested(item, anchor)
        onShowAllClicked: title => page.showAll(title)
    }
    // Scrolling the results or Explore puts the keyboard away.
    Connections {
        target: results.list
        function onMovementStarted() { if (field.editing) field.done() }
    }
    Connections {
        target: explore.list
        function onMovementStarted() { if (field.editing) field.done() }
        function onMovementEnded() { page.exploreAtTop = explore.list.atYBeginning }
    }
    // Recent searches sit above Explore: when one goes (or comes back with Undo) while the page
    // is at its top, it stays at its top instead of sliding under the field.
    property bool exploreAtTop: true
    Connections {
        target: suggest
        function onRecentChanged() {
            if (page.exploreAtTop && !page.showingResults)
                Qt.callLater(() => explore.list.positionViewAtBeginning())
        }
    }

    Component {
        id: resultsLead
        Column {
            spacing: MTokens.space.m
            // Suggestions while typing.
            Column {
                objectName: "suggestionList"
                width: parent.width
                visible: page.suggesting && (suggestionRows.count > 0 || libraryRows.count > 0)
                Repeater {
                    id: suggestionRows
                    model: {
                        if (!page.suggesting)
                            return []
                        const recent = suggest.recent.slice(0, 2)
                        const seen = recent.map(r => r.toLowerCase())
                        const rows = recent.map(r => ({ text: r, recent: true }))
                        for (const s of suggest.suggestions) {
                            if (rows.length >= 6)
                                break
                            if (seen.indexOf(s.toLowerCase()) < 0)
                                rows.push({ text: s, recent: false })
                        }
                        return rows
                    }
                    delegate: MListRow {
                        required property var modelData
                        objectName: "suggestionRow"
                        width: page.width
                        leftPadding: page.sideMargin
                        size: "oneLine"
                        iconName: modelData.recent ? "history" : "search"
                        kindLabel: modelData.recent ? qsTr("Recent search") : qsTr("Suggestion")
                        title: modelData.text
                        showMore: false
                        onClicked: page.submit(modelData.text)
                    }
                }
                Repeater {
                    id: libraryRows
                    model: page.suggesting ? suggest.libraryMatches : []
                    delegate: MListRow {
                        required property var modelData
                        objectName: "libraryMatchRow"
                        width: page.width
                        leftPadding: page.sideMargin
                        size: "song"
                        kindLabel: qsTr("Song in your library")
                        title: modelData.title || ""
                        subtitle: qsTr("In your library") + " \u2022 " + (modelData.artistsText || (modelData.artists || []).map(a => a.name).join(", "))
                        artworkUrl: modelData.thumbnail || ""
                        artworkTint: MTokens.tintFor(modelData.videoId || modelData.title || "")
                        trackId: modelData.videoId || ""
                        onActivated: {
                            field.done()
                            page.playRequested([modelData], 0, qsTr("Your library"))
                        }
                        onMoreRequested: anchor => page.menuRequested(modelData, anchor)
                    }
                }
                Rectangle {
                    x: page.sideMargin
                    width: parent.width - 2 * page.sideMargin
                    height: 1
                    color: Theme.divider
                    visible: page.query !== ""
                }
            }
            // Filter chips: All, then the kinds YouTube Music offers for this query.
            ListView {
                id: searchChips
                objectName: "searchChips"
                width: parent.width
                /** The tallest chip so far (a binding to the content's height would loop). */
                property real tallest: 0
                height: visible ? tallest : 0
                visible: page.query !== "" && (resultsModel.chips.length > 0 || page.activeChip !== "")
                orientation: ListView.Horizontal
                leftMargin: page.sideMargin
                rightMargin: page.sideMargin
                spacing: MTokens.space.s
                boundsBehavior: Flickable.StopAtBounds
                model: [{ label: "", params: "" }].concat(resultsModel.chips)
                Accessible.role: Accessible.List
                Accessible.name: qsTr("Filters")
                delegate: MChip {
                    required property var modelData
                    onHeightChanged: searchChips.tallest = Math.max(searchChips.tallest, height)
                    Component.onCompleted: searchChips.tallest = Math.max(searchChips.tallest, height)
                    checkable: true
                    checked: page.activeChip === modelData.label
                    text: modelData.label === "" ? qsTr("All") : modelData.label
                    onClicked: {
                        page.filterBy(modelData.label, modelData.params)
                        checked = Qt.binding(() => page.activeChip === modelData.label) // the click toggled it
                    }
                }
            }
            // The top result.
            Column {
                objectName: "topResult"
                width: parent.width
                visible: page.activeChip === "" && resultsModel.topResult.title !== undefined && resultsModel.count > 0
                MText {
                    x: page.sideMargin
                    width: parent.width - 2 * page.sideMargin
                    height: Math.max(MTokens.touchTarget, implicitHeight)
                    verticalAlignment: Text.AlignVCenter
                    role: "title"
                    text: qsTr("Top result")
                    Accessible.role: Accessible.Heading
                    Accessible.name: text
                    Accessible.ignored: false
                }
                MListRow {
                    readonly property var card: resultsModel.topResult
                    width: parent.width
                    leftPadding: page.sideMargin
                    size: "twoLine"
                    leading: card.kind === "artist" ? "avatar" : "artwork"
                    kindLabel: card.kind === "artist" ? qsTr("Artist") : card.kind === "album" ? qsTr("Album") : card.kind === "playlist" ? qsTr("Playlist") : card.kind === "video" ? qsTr("Video") : card.kind === "song" ? qsTr("Song") : ""
                    title: card.title || ""
                    subtitle: card.subtitle || ""
                    artworkUrl: card.thumbnail || ""
                    artworkTint: MTokens.tintFor(card.browseId || card.videoId || card.title || "")
                    onClicked: page.openCard(card)
                    onMoreRequested: anchor => page.menuRequested(card, anchor)
                }
            }
            // Nothing found.
            Column {
                objectName: "noResults"
                x: page.sideMargin
                width: parent.width - 2 * page.sideMargin
                visible: page.query !== "" && !resultsModel.loading && resultsModel.error === "" && resultsModel.count === 0
                spacing: MTokens.space.s
                topPadding: MTokens.space.xl
                Icon { anchors.horizontalCenter: parent.horizontalCenter; name: "search"; size: 40; color: Theme.textSecondary }
                MText {
                    width: parent.width
                    role: "titleSmall"
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    text: qsTr("No results for \u201c%1\u201d").arg(page.query)
                    Accessible.role: Accessible.StaticText
                    Accessible.name: text
                    Accessible.ignored: false
                }
                MText {
                    width: parent.width
                    secondary: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    text: qsTr("Check the spelling, or try fewer or different words.")
                }
            }
        }
    }
}
