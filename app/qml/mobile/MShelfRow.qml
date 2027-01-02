import QtQuick
import YtmDesktop

// One shelf of a ShelfPageModel on the phone (14.6.1, 14.6.2, ADR-0301): the same rows the desktop
// ShelfPage draws, laid out for a thumb.
//   - song shelves: paged columns of rows (MQuickPicks); in search results the first four rows
//     and "Show all"; filtered results list every song
//   - mood and genre buttons: a grid of tiles (2 columns on a phone); YouTube Music's untitled
//     entry buttons (New releases, Charts, Moods & genres) as chips
//   - anything else: a carousel of 152 dp cards; filtered results list them as rows
// The header is a TalkBack heading with the shelf's "More" button (48 dp) when it has one.
Column {
    id: row
    /** The shelf: {title, strapline, moreBrowseId, moreBrowseParams, cards[], tracks[]}. */
    property var shelf: ({})
    /** "browse" (Home, Explore, moods), "results" (search, all) or "filtered" (search, one kind). */
    property string mode: "browse"
    property real sideMargin: 16
    property string sizeClass: "compact"

    signal openCard(var card)
    signal playTracks(var tracks, int index)
    signal menu(var item, Item anchor)
    signal moreClicked()
    signal showAllClicked()

    readonly property var cards: shelf.cards || []
    readonly property var tracks: shelf.tracks || []
    readonly property string title: shelf.title || ""
    readonly property bool moods: cards.length > 0 && cards.every(c => c.kind === "mood")
    /** YouTube Music's untitled row of entry buttons on Explore. */
    readonly property bool entryChips: moods && title === "" && cards.length <= 4
    readonly property bool songs: cards.length === 0 && tracks.length > 0
    readonly property bool hasMore: (shelf.moreBrowseId || "") !== "" && mode === "browse"
    readonly property int moodColumns: sizeClass === "compact" ? 2 : sizeClass === "medium" ? 3 : 4

    /** "Album", "Artist": spoken before a card's title. */
    function kindLabel(kind) {
        switch (kind) {
        case "album": return qsTr("Album")
        case "single": return qsTr("Single")
        case "playlist": return qsTr("Playlist")
        case "artist": return qsTr("Artist")
        case "video": return qsTr("Video")
        case "song": return qsTr("Song")
        case "episode": return qsTr("Episode")
        case "podcast": return qsTr("Podcast")
        default: return ""
        }
    }
    function artistsText(t) {
        return t.artistsText || (t.artists || []).map(a => a.name).join(", ")
    }
    function entryIcon(card) {
        if (card.browseId === "FEmusic_charts")
            return "explore"
        if (card.browseId === "FEmusic_moods_and_genres")
            return "radio"
        return "album"
    }

    width: parent ? parent.width : 360
    spacing: MTokens.space.s

    // --- Header ---
    Item {
        id: header
        objectName: "shelfHeader"
        visible: row.title !== "" && !row.entryChips
        width: row.width
        height: Math.max(MTokens.touchTarget, headerTexts.implicitHeight)
        Column {
            id: headerTexts
            anchors.left: parent.left
            anchors.leftMargin: row.sideMargin
            anchors.right: moreButton.visible ? moreButton.left : parent.right
            anchors.rightMargin: moreButton.visible ? MTokens.space.xs : row.sideMargin
            anchors.verticalCenter: parent.verticalCenter
            MText {
                width: parent.width
                visible: text !== ""
                role: "caption"
                secondary: true
                text: row.shelf.strapline || ""
            }
            MText {
                objectName: "shelfTitle"
                width: parent.width
                role: "title"
                text: row.title
                wrapMode: Text.Wrap
                maximumLineCount: 2
                Accessible.role: Accessible.Heading
                Accessible.name: text
                Accessible.ignored: false
            }
        }
        MButton {
            id: moreButton
            objectName: "shelfMore"
            visible: row.hasMore || (row.mode === "results" && row.songs && row.tracks.length > 4)
            anchors.right: parent.right
            anchors.rightMargin: row.sideMargin - MTokens.space.m
            anchors.verticalCenter: parent.verticalCenter
            variant: "text"
            text: row.hasMore ? qsTr("More") : qsTr("Show all")
            Accessible.name: (row.hasMore ? qsTr("More: %1") : qsTr("Show all: %1")).arg(row.title)
            onClicked: row.hasMore ? row.moreClicked() : row.showAllClicked()
        }
    }

    // --- Entry chips (Explore's New releases, Charts, Moods & genres) ---
    Flow {
        visible: row.entryChips
        x: row.sideMargin
        width: row.width - 2 * row.sideMargin
        spacing: MTokens.space.s
        Repeater {
            model: row.entryChips ? row.cards : []
            delegate: MChip {
                required property var modelData
                text: modelData.title
                iconName: row.entryIcon(modelData)
                onClicked: row.openCard(modelData)
            }
        }
    }

    // --- Mood and genre tiles ---
    Grid {
        id: moodGrid
        visible: row.moods && !row.entryChips
        x: row.sideMargin
        width: row.width - 2 * row.sideMargin
        columns: row.moodColumns
        spacing: MTokens.space.s
        readonly property real cellWidth: (width - (columns - 1) * spacing) / columns
        Repeater {
            model: row.moods && !row.entryChips ? row.cards : []
            delegate: MMoodTile {
                required property var modelData
                width: moodGrid.cellWidth
                text: modelData.title
                stripe: MTokens.tintFor(modelData.browseParams || modelData.title)
                onClicked: row.openCard(modelData)
            }
        }
    }

    // --- Songs: paged columns (browse) ---
    MQuickPicks {
        objectName: "quickPicks"
        visible: row.songs && row.mode === "browse"
        width: row.width
        sideMargin: row.sideMargin
        title: row.title
        tracks: visible ? row.tracks : []
        onPlay: index => row.playTracks(row.tracks, index)
        onTrackMenu: (track, anchor) => row.menu(track, anchor)
    }

    // --- Songs: rows (search results) ---
    Column {
        visible: row.songs && row.mode !== "browse"
        width: row.width
        Repeater {
            model: row.songs && row.mode !== "browse" ? (row.mode === "results" ? row.tracks.slice(0, 4) : row.tracks) : []
            delegate: MListRow {
                required property var modelData
                required property int index
                width: row.width
                leftPadding: row.sideMargin
                size: "song"
                kindLabel: qsTr("Song")
                title: modelData.title || ""
                subtitle: row.artistsText(modelData) + (modelData.durationLabel ? " \u2022 " + modelData.durationLabel : "")
                artworkUrl: modelData.thumbnail || ""
                artworkTint: MTokens.tintFor(modelData.videoId || modelData.title || "")
                dimmed: modelData.available === false
                trackId: modelData.videoId || ""
                onActivated: row.playTracks(row.tracks, index)
                onMoreRequested: anchor => row.menu(modelData, anchor)
            }
        }
    }

    // --- Cards: a carousel (browse, results) ---
    ListView {
        id: carousel
        objectName: "shelfCarousel"
        visible: row.cards.length > 0 && !row.moods && row.mode !== "filtered"
        width: row.width
        /** The tallest card so far (a binding to the content's height would loop). */
        property real tallest: 0
        height: visible ? tallest : 0
        orientation: ListView.Horizontal
        leftMargin: row.sideMargin
        rightMargin: row.sideMargin
        spacing: MTokens.space.m
        boundsBehavior: Flickable.StopAtBounds
        clip: false
        model: visible ? row.cards : []
        Accessible.role: Accessible.List
        Accessible.name: row.title
        delegate: MCard {
            required property var modelData
            onHeightChanged: carousel.tallest = Math.max(carousel.tallest, height)
            Component.onCompleted: carousel.tallest = Math.max(carousel.tallest, height)
            title: modelData.title || ""
            subtitle: modelData.subtitle || ""
            kindLabel: row.kindLabel(modelData.kind)
            artworkUrl: modelData.thumbnail || ""
            artworkTint: MTokens.tintFor(modelData.browseId || modelData.videoId || modelData.title || "")
            round: modelData.kind === "artist"
            onClicked: row.openCard(modelData)
            onPlayRequested: row.openCard(modelData)
            onMoreRequested: anchor => row.menu(modelData, anchor)
        }
    }

    // --- Cards: rows (filtered results) ---
    Column {
        visible: row.cards.length > 0 && !row.moods && row.mode === "filtered"
        width: row.width
        Repeater {
            model: row.cards.length > 0 && !row.moods && row.mode === "filtered" ? row.cards : []
            delegate: MListRow {
                required property var modelData
                width: row.width
                leftPadding: row.sideMargin
                size: "twoLine"
                leading: modelData.kind === "artist" ? "avatar" : "artwork"
                kindLabel: row.kindLabel(modelData.kind)
                title: modelData.title || ""
                subtitle: modelData.subtitle || ""
                artworkUrl: modelData.thumbnail || ""
                artworkTint: MTokens.tintFor(modelData.browseId || modelData.videoId || modelData.title || "")
                onClicked: row.openCard(modelData)
                onMoreRequested: anchor => row.menu(modelData, anchor)
            }
        }
    }
}
