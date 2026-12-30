import QtQuick
import YtmDesktop

// The fallback for pushed pages that have no page of their own yet (results, charts, Jam,
// devices): a header with the artwork, title and the Play / Shuffle buttons, then tracks.
// Albums and playlists are MCollectionPage, artists MArtistPage and browse pages MSeeAllPage
// (14.6.3, 14.6.4).
MPage {
    id: page
    readonly property var props: route.props || {}
    readonly property string kind: route.page
    readonly property bool yours: props.yours === true
    title: props.title || kind
    headerShowsTitle: true
    flickable: list

    ListModel { id: tracks }
    /** Removes a row with Undo. Page scope, not the delegate's: the row is gone when Undo runs. */
    function removeTrack(at) {
        const t = tracks.get(at)
        const removed = { title: t.title, artistsText: t.artistsText, durationLabel: t.durationLabel, tint: t.tint }
        tracks.remove(at)
        page.toast(qsTr("Removed %1").arg(removed.title), qsTr("Undo"), () => tracks.insert(Math.min(at, tracks.count), removed))
    }
    // The shell sets `demo` after the page is created.
    onDemoChanged: fill()
    Component.onCompleted: fill()
    function fill() {
        const picks = page.demo ? page.demo.quickPicks : []
        if (tracks.count > 0)
            return
        for (let i = 0; i < 8 && picks.length > 0; ++i) {
            const t = picks[i % picks.length]
            tracks.append({ title: t.title + (i >= picks.length ? " (" + qsTr("Reprise") + ")" : ""), artistsText: t.artistsText, durationLabel: t.durationLabel, tint: t.tint })
        }
    }

    ListView {
        id: list
        objectName: "detailList"
        anchors.fill: parent
        bottomMargin: page.bottomClearance
        model: tracks
        header: Column {
            width: list.width
            spacing: MTokens.space.l
            topPadding: MTokens.space.s
            bottomPadding: MTokens.space.m
            MArtwork {
                anchors.horizontalCenter: parent.horizontalCenter
                width: Math.min(240, parent.width - 2 * page.sideMargin)
                height: width
                round: page.kind === "artist"
                tint: page.props.tint || Theme.surfaceRaised
                identity: page.title
                iconName: page.kind === "artist" ? "person" : "album"
                radius: MTokens.radius.m
            }
            Column {
                x: page.sideMargin
                width: parent.width - 2 * page.sideMargin
                MText {
                    width: parent.width
                    role: "headlineSmall"
                    horizontalAlignment: Text.AlignHCenter
                    text: page.title
                    wrapMode: Text.Wrap
                    maximumLineCount: 3
                    Accessible.role: Accessible.Heading
                    Accessible.name: text
                    Accessible.ignored: false
                }
                MText {
                    width: parent.width
                    visible: text !== ""
                    secondary: true
                    horizontalAlignment: Text.AlignHCenter
                    text: page.props.subtitle || ""
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                }
            }
            // Side by side, or stacked when big fonts make them too wide for one line.
            Grid {
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: MTokens.space.s
                columns: playButton.implicitWidth + shuffleButton.implicitWidth + spacing <= parent.width - 2 * page.sideMargin ? 2 : 1
                horizontalItemAlignment: Grid.AlignHCenter
                MButton { id: playButton; objectName: "detailPlay"; iconName: "play"; text: qsTr("Play"); onClicked: page.toast(qsTr("Playing %1").arg(page.title), "", null) }
                MButton { id: shuffleButton; variant: "tonal"; iconName: "shuffle"; text: qsTr("Shuffle"); onClicked: page.toast(qsTr("Shuffling %1").arg(page.title), "", null) }
            }
        }
        delegate: MSwipeRow {
            id: swipe
            required property int index
            required property string title
            required property string artistsText
            required property string durationLabel
            required property string tint
            width: list.width
            swipeEnabled: page.yours
            a11yActions: page.yours ? [{ name: removeText, run: () => swipe.remove() }] : []
            onRemoveRequested: page.removeTrack(index)
            MListRow {
                width: swipe.width
                size: "song"
                kindLabel: qsTr("Song")
                title: swipe.title
                subtitle: swipe.artistsText
                trailingText: swipe.durationLabel
                artworkTint: swipe.tint
                onClicked: page.toast(qsTr("Playing %1").arg(swipe.title), "", null)
                onMoreRequested: anchor => page.menuRequested({ videoId: "", title: swipe.title, artistsText: swipe.artistsText }, anchor)
            }
        }
    }
}
