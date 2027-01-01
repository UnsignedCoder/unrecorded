import QtQuick
import YtmDesktop

// An artist on a phone (14.6.4, MOBILE_UX.md "Artist"): the artist's picture edge to edge under
// the status bar and the top app bar (an immersive page, ADR-0307). It scrolls away at half
// speed (parallax), stretches when pulled down, and the bar turns solid with the name once it
// has gone. The name sits on the picture's lower edge; below it the audience, then Play (the
// top songs in order), Radio and Subscribe. Then the shelves: top songs as rows, albums,
// singles, videos and similar artists as card rows, each with "See all" when YouTube Music
// has a page for it.
//
// Data: ArtistPageModel (cached-first, refreshed in the background). With the preview's
// fixtures it uses a stand-in of the same shape (ADR-0305).
MPage {
    id: page
    readonly property var props: route.props || {}
    readonly property string channelId: props.channelId || props.browseId || ""
    readonly property var fixtures: demo ? demo.library || null : null
    property var fake: null
    readonly property var src: fake ? fake : real
    readonly property var head: src.header || {}
    readonly property string name: head.name || props.title || ""
    /** The top-songs shelf, if any (Play plays it). */
    readonly property var topSongs: {
        for (let i = 0; i < src.count; ++i) {
            const r = src.get(i)
            if (r && r.kind === "songs")
                return r
        }
        return null
    }

    title: name
    immersive: true
    headerShowsTitle: true
    headerCollapsed: list.contentY - list.originY > heroHeight - topClearance - MTokens.space.l
    flickable: list

    /** The picture's height: most of a portrait screen, a 16:9 band in landscape and on wide windows. */
    readonly property real heroHeight: {
        const wide = width > height || sizeClass !== "compact"
        const h = wide ? Math.min(width * 9 / 16, height * 0.6) : Math.min(width * 0.9, height * 0.55)
        return Math.max(topClearance + 140, h)
    }

    onReadyChanged: attach()
    onDemoChanged: attach()
    function attach() {
        if (!ready || fake || !fixtures)
            return
        fake = fixtures.makeArtist(page, channelId, props)
        fake.toast.connect(message => page.toast(message, "", null))
    }

    ArtistPageModel {
        id: real
        channelId: page.ready && !page.fixtures ? page.channelId : ""
        onToast: message => page.toast(message, "", null)
    }

    function playTracks(tracks, index, title) {
        if (fixtures)
            fixtures.playTracks(tracks, index, title)
        else
            EngineBridge.playTracks(tracks, index, title)
    }
    function play() {
        if (topSongs && (topSongs.tracks || []).length > 0)
            playTracks(topSongs.tracks, 0, name)
        else
            src.shuffle()
    }
    /** A card: songs and videos play, everything else opens its page. */
    function openCard(card) {
        if ((card.kind === "song" || card.kind === "video") && card.videoId) {
            playTracks([{ videoId: card.videoId, title: card.title, thumbnail: card.thumbnail || "", artists: card.artists || [],
                          artistsText: (card.artists || []).map(a => a.name).join(", ") }], 0, card.title)
            return
        }
        nav.openCard(card)
    }
    function seeAll(shelf) {
        // An artist section (albums, singles, videos) is a grid page; a playlist or album id opens its own page.
        if (shelf.moreBrowseParams)
            nav.go("seeall", { browseId: shelf.moreBrowseId, browseParams: shelf.moreBrowseParams, title: shelf.title || "" })
        else
            nav.openMore(shelf.moreBrowseId, shelf.moreBrowseParams || "", shelf.title || "")
    }

    ListView {
        id: list
        objectName: "artistList"
        anchors.fill: parent
        bottomMargin: page.bottomClearance
        model: page.src
        spacing: MTokens.space.l
        Accessible.role: Accessible.List
        Accessible.name: page.name
        readonly property real scrolledBy: contentY - originY

        /** The user has scrolled this list (the header no longer pins it to the top). */
        property bool userScrolled: false
        onMovementStarted: userScrolled = true

        header: Column {
            width: list.width
            spacing: MTokens.space.m
            bottomPadding: MTokens.space.s
            // The header grows as the page loads: stay at the top until the user scrolls.
            onHeightChanged: if (!list.userScrolled) list.positionViewAtBeginning()

            // The picture: parallax on scroll, stretch on overscroll.
            Item {
                id: hero
                objectName: "artistHero"
                width: parent.width
                height: page.heroHeight
                clip: list.scrolledBy >= 0
                readonly property real stretch: Math.max(0, -list.scrolledBy)
                readonly property real lag: Theme.animationsEnabled ? Math.max(0, list.scrolledBy) * 0.5 : 0
                MArtwork {
                    objectName: "artistImage"
                    width: parent.width
                    height: parent.height + hero.stretch
                    y: hero.lag - hero.stretch
                    url: page.head.thumbnail || page.props.thumbnail || ""
                    tint: page.head.tint || page.props.tint || Theme.surfaceRaised
                    identity: page.name
                    iconName: "person"
                    radius: 0
                    Accessible.ignored: true
                }
                // Keeps the status bar and the Back button readable over any picture.
                Rectangle {
                    width: parent.width
                    height: page.topClearance + MTokens.space.xl
                    y: hero.lag - hero.stretch
                    Accessible.ignored: true
                    gradient: Gradient {
                        GradientStop { position: 0; color: Qt.alpha(Theme.background, 0.75) }
                        GradientStop { position: 1; color: Qt.alpha(Theme.background, 0) }
                    }
                }
                // Fades the picture into the page under the name.
                Rectangle {
                    anchors.bottom: parent.bottom
                    width: parent.width
                    height: Math.min(parent.height * 0.6, nameText.height + 96)
                    Accessible.ignored: true
                    gradient: Gradient {
                        GradientStop { position: 0; color: Qt.alpha(Theme.background, 0) }
                        GradientStop { position: 1; color: Theme.background }
                    }
                }
                MText {
                    id: nameText
                    objectName: "artistName"
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    anchors.leftMargin: page.sideMargin
                    anchors.rightMargin: page.sideMargin
                    anchors.bottomMargin: MTokens.space.s
                    role: MTokens.fontScale > 1.3 ? "headline" : "display"
                    text: page.name
                    wrapMode: Text.Wrap
                    maximumLineCount: 3
                    Accessible.role: Accessible.Heading
                    Accessible.name: text
                    Accessible.ignored: false
                }
            }
            MText {
                objectName: "artistMeta"
                x: page.sideMargin
                width: parent.width - 2 * page.sideMargin
                visible: text !== ""
                secondary: true
                wrapMode: Text.Wrap
                text: [page.head.monthlyListeners || "", page.head.subscribers ? qsTr("%1 subscribers").arg(page.head.subscribers) : ""].filter(s => s !== "").join(" • ")
            }
            // Play and Radio side by side (stacked at big font sizes), Subscribe after them.
            Flow {
                id: actions
                x: page.sideMargin
                width: parent.width - 2 * page.sideMargin
                spacing: MTokens.space.s
                MButton {
                    objectName: "artistPlay"
                    iconName: "play"
                    text: qsTr("Play")
                    enabled: page.topSongs !== null || (page.head.shuffleId || "") !== ""
                    Accessible.name: qsTr("Play %1").arg(page.name)
                    onClicked: page.play()
                }
                MButton {
                    objectName: "artistRadio"
                    variant: "tonal"
                    iconName: "radio"
                    text: qsTr("Radio")
                    enabled: (page.head.radioId || "") !== ""
                    Accessible.name: qsTr("%1 radio").arg(page.name)
                    onClicked: page.src.radio()
                }
                MButton {
                    objectName: "artistSubscribe"
                    variant: page.head.subscribed ? "tonal" : "outlined"
                    iconName: page.head.subscribed ? "check" : "add"
                    text: page.head.subscribed ? qsTr("Subscribed") : qsTr("Subscribe")
                    Accessible.role: Accessible.CheckBox
                    Accessible.checkable: true
                    Accessible.checked: page.head.subscribed === true
                    Accessible.name: qsTr("Subscribe to %1").arg(page.name)
                    onClicked: page.src.setSubscribed(!page.head.subscribed)
                }
            }
            // About: three lines, More expands.
            Column {
                x: page.sideMargin
                width: parent.width - 2 * page.sideMargin
                visible: (page.head.description || "") !== ""
                property bool expanded: false
                MText {
                    id: about
                    width: parent.width
                    secondary: true
                    text: page.head.description || ""
                    wrapMode: Text.Wrap
                    maximumLineCount: parent.expanded ? 1000 : 3
                    elide: Text.ElideRight
                }
                MButton {
                    visible: about.truncated || parent.expanded
                    variant: "text"
                    text: parent.expanded ? qsTr("Less") : qsTr("More")
                    Accessible.name: parent.expanded ? qsTr("Show less about %1").arg(page.name) : qsTr("More about %1").arg(page.name)
                    onClicked: parent.expanded = !parent.expanded
                }
            }
            MSkeletonRows {
                width: parent.width
                visible: page.src.loading && page.src.count === 0
                count: 5
                sideMargin: page.sideMargin
            }
            MEmptyState {
                objectName: "artistError"
                width: parent.width
                visible: !page.src.loading && page.src.count === 0 && (page.src.error || "") !== ""
                error: true
                iconName: "warning"
                title: qsTr("Couldn't load this artist")
                body: page.src.error || ""
                actionText: qsTr("Retry")
                onActionClicked: page.src.reload()
            }
        }

        delegate: Loader {
            id: shelfLoader
            required property int index
            required property var model
            width: list.width
            sourceComponent: model.kind === "songs" ? songsShelf : cardShelf
            // What the shelf components read.
            readonly property var shelf: ({ title: model.title || "", moreBrowseId: model.moreBrowseId || "", moreBrowseParams: model.moreBrowseParams || "",
                                            kind: model.kind || "cards", cards: model.cards || [], tracks: model.tracks || [] })
        }
    }

    // Top songs: five rows and "See all".
    Component {
        id: songsShelf
        Column {
            readonly property var shelf: parent ? parent.shelf : ({})
            width: list.width
            Item {
                width: parent.width
                height: Math.max(MTokens.touchTarget, songsHeading.implicitHeight)
                MText {
                    id: songsHeading
                    anchors.left: parent.left
                    anchors.leftMargin: page.sideMargin
                    anchors.right: songsMore.visible ? songsMore.left : parent.right
                    anchors.rightMargin: MTokens.space.s
                    anchors.verticalCenter: parent.verticalCenter
                    role: "title"
                    text: shelf.title || ""
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    Accessible.role: Accessible.Heading
                    Accessible.name: text
                    Accessible.ignored: false
                }
                MButton {
                    id: songsMore
                    objectName: "shelfMore"
                    visible: (shelf.moreBrowseId || "") !== ""
                    anchors.right: parent.right
                    anchors.rightMargin: page.sideMargin - MTokens.space.m
                    anchors.verticalCenter: parent.verticalCenter
                    variant: "text"
                    text: qsTr("See all")
                    Accessible.name: qsTr("See all: %1").arg(shelf.title || "")
                    onClicked: page.seeAll(shelf)
                }
            }
            Repeater {
                model: (shelf.tracks || []).slice(0, 5)
                delegate: MListRow {
                    required property var modelData
                    required property int index
                    objectName: "topSong_" + index
                    width: list.width
                    size: "song"
                    kindLabel: qsTr("Song")
                    title: modelData.title || ""
                    subtitle: modelData.albumName || modelData.artistsText || ""
                    artworkUrl: modelData.thumbnail || ""
                    artworkTint: modelData.tint || Theme.surfaceRaised
                    trailingText: modelData.durationLabel || ""
                    trackId: modelData.videoId || ""
                    onActivated: page.playTracks(shelf.tracks, index, shelf.title)
                    onMoreRequested: anchor => page.menuRequested(modelData, anchor)
                }
            }
        }
    }
    // Albums, singles, videos, similar artists.
    Component {
        id: cardShelf
        MShelf {
            readonly property var shelf: parent ? parent.shelf : ({})
            width: list.width
            title: shelf.title || ""
            items: shelf.cards || []
            round: shelf.kind === "artists"
            sideMargin: page.sideMargin
            showMore: (shelf.moreBrowseId || "") !== ""
            moreText: qsTr("See all")
            onMoreClicked: page.seeAll(shelf)
            onCardClicked: card => page.openCard(card)
            onCardMenu: (card, anchor) => page.menuRequested(card, anchor)
        }
    }

    MPullToRefresh {
        id: refresher
        target: list
        y: page.topClearance
        onRefreshRequested: page.src.reload()
    }
    Timer {
        interval: 400
        repeat: true
        running: refresher.refreshing
        onTriggered: if (!page.src.loading) refresher.refreshing = false
    }
}
