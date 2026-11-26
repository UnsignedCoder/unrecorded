import QtQuick
import YtmDesktop

// Playlist / album / liked songs: header (art, title, subtitle, play + shuffle) and the tracks.
// Phase 7.7/7.8 add in-playlist search, editing and download.
ListView {
    id: page
    required property var router
    property string kind: "playlist"   // "playlist", "album", "liked"
    property string sourceId: ""
    signal trackMenu(var track, real x, real y)

    clip: true
    boundsBehavior: Flickable.StopAtBounds
    leftMargin: Theme.spacing.xl
    rightMargin: Theme.spacing.xl
    bottomMargin: Theme.spacing.xxl
    reuseItems: true
    model: TrackListModel {
        id: tracks
        kind: page.kind === "playlist" && page.sourceId === "LM" ? "liked" : page.kind
        sourceId: page.sourceId
    }

    header: Row {
        width: page.width - page.leftMargin - page.rightMargin
        spacing: Theme.spacing.xl
        topPadding: Theme.spacing.xl
        bottomPadding: Theme.spacing.xl
        Artwork {
            width: 224
            height: 224
            url: tracks.header.thumbnail || ""
            sizePx: 544
            radius: Theme.radius.l
        }
        Column {
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width - 224 - Theme.spacing.xl
            spacing: Theme.spacing.s
            Label { width: parent.width; role: "display"; text: tracks.header.title || (tracks.loading ? "" : qsTr("Untitled")) }
            Label { width: parent.width; secondary: true; text: tracks.header.subtitle || "" }
            Label {
                width: parent.width
                visible: (tracks.header.description || "") !== ""
                secondary: true
                role: "caption"
                wrapMode: Text.Wrap
                maximumLineCount: 3
                text: tracks.header.description || ""
            }
            Row {
                spacing: Theme.spacing.m
                topPadding: Theme.spacing.m
                Button { text: qsTr("Play"); iconName: "play"; enabled: tracks.count > 0; onClicked: tracks.playAt(0) }
                Button { text: qsTr("Shuffle"); iconName: "shuffle"; variant: "tonal"; enabled: tracks.count > 0; onClicked: tracks.shuffleAll() }
            }
            Skeleton { visible: tracks.loading; width: 240; height: 16 }
            ErrorState {
                visible: tracks.error !== "" && !tracks.loading
                text: page.kind === "album" ? qsTr("Couldn't load this album") : qsTr("Couldn't load this playlist")
                detail: tracks.error
                onRetry: tracks.reload()
            }
        }
    }

    delegate: TrackRow {
        required property var model
        required property int index
        width: page.width - page.leftMargin - page.rightMargin
        track: model
        number: page.kind === "album" ? index + 1 : -1
        showAlbum: page.kind !== "album"
        current: PlayerBridge.hasTrack && PlayerBridge.track.videoId === model.videoId
        onPlay: tracks.playAt(index)
        onMenuRequested: (x, y) => page.trackMenu(tracks.get(index), x, y)
        onArtistClicked: (id) => page.router.go("artist", { channelId: id })
        onAlbumClicked: (id) => page.router.go("album", { browseId: id })
    }
}
