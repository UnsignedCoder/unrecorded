import QtQuick
import YtmDesktop

// Artist page (7.8): a banner header (art, name, monthly audience, description) with Shuffle,
// Mix and Subscribe, then the artist's shelves in YTM's order: top songs (columns of rows),
// albums, singles & EPs, videos, live performances, featured on, playlists, and similar
// artists ("Fans might also like", round cards). "See all" opens the shelf's own page.
ListView {
    id: page
    required property var router
    property string channelId: ""
    signal cardMenu(var card, real x, real y)
    signal trackMenu(var track, real x, real y)
    signal toast(string text)

    readonly property var head: artist.header

    clip: true
    spacing: Theme.spacing.xxl
    boundsBehavior: Flickable.StopAtBounds
    leftMargin: Theme.spacing.xl
    rightMargin: Theme.spacing.xl
    bottomMargin: Theme.spacing.xxl
    reuseItems: true
    // Shown from this session's copy, refreshed in the background: shelves that change move,
    // appear and vanish (ADR-0180, ADR-0182). Theme.motion tokens only.
    add: Transition {
        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.list; easing.type: Easing.OutCubic }
    }
    remove: Transition {
        NumberAnimation { property: "opacity"; to: 0; duration: Theme.motion.list }
    }
    displaced: Transition {
        NumberAnimation { property: "y"; duration: Theme.motion.list; easing.type: Easing.OutCubic }
        NumberAnimation { property: "opacity"; to: 1; duration: Theme.motion.list }
    }
    move: Transition {
        NumberAnimation { property: "y"; duration: Theme.motion.list; easing.type: Easing.OutCubic }
        NumberAnimation { property: "opacity"; to: 1; duration: Theme.motion.list }
    }
    model: ArtistPageModel {
        id: artist
        channelId: page.channelId
        onToast: (message) => page.toast(message)
    }

    function openCard(card) {
        if (card.videoId !== "" && (card.kind === "song" || card.kind === "video")) {
            EngineBridge.playTracks([{ videoId: card.videoId, title: card.title, thumbnail: card.thumbnail, artists: card.artists }], 0, card.title)
            return
        }
        if (!page.router.openCard(card))
            page.toast(qsTr("Nothing to open here yet"))
    }

    header: Item {
        width: page.width - page.leftMargin - page.rightMargin
        height: banner.height + Theme.spacing.xl * 2
        Row {
            id: banner
            y: Theme.spacing.xl
            width: parent.width
            spacing: Theme.spacing.xl
            Artwork {
                width: 200
                height: 200
                url: page.head.thumbnail || ""
                sizePx: 544
                round: true
            }
            Column {
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width - 200 - Theme.spacing.xl
                spacing: Theme.spacing.s
                Label { width: parent.width; role: "display"; text: page.head.name || "" }
                Label {
                    width: parent.width
                    secondary: true
                    visible: text !== ""
                    text: [page.head.monthlyListeners || "", page.head.subscribers ? qsTr("%1 subscribers").arg(page.head.subscribers) : ""]
                          .filter((s) => s !== "").join(" • ")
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
                Skeleton { visible: artist.loading; width: 260; height: 18 }
                ErrorState {
                    visible: artist.error !== "" && !artist.loading
                    text: qsTr("Couldn't load this artist")
                    detail: artist.error
                    onRetry: artist.reload()
                }
                Row {
                    spacing: Theme.spacing.m
                    topPadding: Theme.spacing.m
                    visible: !artist.loading && artist.error === ""
                    Button { text: qsTr("Shuffle"); iconName: "shuffle"; enabled: (page.head.shuffleId || "") !== ""; onClicked: artist.shuffle() }
                    Button { text: qsTr("Mix"); iconName: "radio"; variant: "tonal"; enabled: (page.head.radioId || "") !== ""; onClicked: artist.radio() }
                    Button {
                        text: page.head.subscribed ? qsTr("Subscribed") : qsTr("Subscribe")
                        iconName: page.head.subscribed ? "check" : "add"
                        variant: page.head.subscribed ? "tonal" : "text"
                        ToolTip { text: qsTr("Sign in to subscribe"); visible: parent.hovered && !EngineBridge.signedIn }
                        onClicked: artist.setSubscribed(!page.head.subscribed)
                    }
                }
            }
        }
    }

    delegate: Column {
        id: row
        required property var model
        required property int index
        readonly property var cards: row.model.cards || []
        width: page.width - page.leftMargin - page.rightMargin
        spacing: Theme.spacing.m

        TrackShelf {
            visible: row.model.kind === "songs"
            width: row.width
            shelf: row.model
            rowsPerColumn: 5
            columnWidth: row.width
            onPlay: (tracks, i) => EngineBridge.playTracks(tracks, i, row.model.title)
            onTrackMenu: (t, x, y) => page.trackMenu(t, x, y)
            onArtistClicked: (id) => page.router.go("artist", { channelId: id })
            onAlbumClicked: (id) => page.router.go("album", { browseId: id })
            onMoreClicked: (id, params) => page.router.openMore(id, params, row.model.title)
        }
        ShelfCarousel {
            visible: row.model.kind !== "songs"
            width: row.width
            artSize: row.model.kind === "artists" ? 150 : 168
            shelf: ({ title: row.model.title, strapline: row.model.strapline, moreBrowseId: row.model.moreBrowseId, cards: row.cards })
            onCardOpened: (c) => page.openCard(c)
            onCardMenu: (c, x, y) => page.cardMenu(c, x, y)
            onMoreClicked: (id) => page.router.openMore(id, row.model.moreBrowseParams, row.model.title)
        }
    }
}
