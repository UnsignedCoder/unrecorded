pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import YtmDesktop

// Now Playing (7.2): large artwork on a background tinted from the artwork's palette, the
// track with links, like/dislike, seek and transport; tabs Up next (the queue), Lyrics
// (synced lyrics arrive in Phase 8) and Related (watch-next related shelves, loaded only
// when the tab is shown).
Rectangle {
    id: root
    color: Theme.background
    clip: true

    PaletteExtractor { id: palette; source: PlayerBridge.track.thumbnail || "" }

    // One lyrics model for the side panel, full screen and the share editor: fetched once per
    // track, and only while lyrics are on screen (8.4).
    LyricsModel {
        id: lyricsModel
        videoId: PlayerBridge.videoId
        playing: PlayerBridge.playing
        active: root.visible && (tabs.currentIndex === 1 || PlayerUi.lyricsFullScreen)
    }

    /** Hands a LyricsView (built-in or a skin's) the model and the palette. */
    function wireLyricsView(item, fullScreen) {
        item.lyrics = lyricsModel
        item.fullScreen = fullScreen
        item.paletteSource = palette
        item.fullScreenToggled.connect(() => PlayerUi.lyricsFullScreen = !PlayerUi.lyricsFullScreen)
    }

    // Palette wash: the artwork's dark tone at the top fading into the theme background.
    Rectangle {
        anchors.fill: parent
        opacity: palette.ready ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: Theme.motion.normal } }
        gradient: Gradient {
            GradientStop { position: 0.0; color: palette.dark }
            GradientStop { position: 1.0; color: Theme.background }
        }
    }

    Keys.onEscapePressed: {
        if (PlayerUi.lyricsShareOpen)
            PlayerUi.lyricsShareOpen = false
        else if (PlayerUi.lyricsFullScreen)
            PlayerUi.lyricsFullScreen = false
        else
            PlayerUi.nowPlayingOpen = false
    }

    IconButton {
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: Theme.spacing.l
        z: 2
        iconName: "chevron-down"
        toolTip: qsTr("Close Now Playing (Esc)")
        onClicked: PlayerUi.nowPlayingOpen = false
    }

    RowLayout {
        anchors.fill: parent
        anchors.margins: Theme.spacing.xxl
        spacing: Theme.spacing.xxl

        // --- Artwork + track ---
        // A plain Item takes the free width: a ColumnLayout would be capped at its children's
        // maximum widths, which all follow the art size (that starved the left side).
        Item {
            id: left
            Layout.fillHeight: true
            Layout.fillWidth: true
        ColumnLayout {
            anchors.fill: parent
            spacing: Theme.spacing.l
            Item { Layout.fillHeight: true }
            Artwork {
                id: art
                readonly property real side: Math.max(160, Math.min(left.width, root.height - 300, 560))
                Layout.preferredWidth: side
                Layout.preferredHeight: side
                Layout.alignment: Qt.AlignHCenter
                url: PlayerBridge.track.thumbnail || ""
                sizePx: 544
                radius: Theme.radius.l
            }
            Label {
                Layout.fillWidth: true
                Layout.maximumWidth: art.side
                Layout.alignment: Qt.AlignHCenter
                horizontalAlignment: Text.AlignHCenter
                role: "headline"
                text: PlayerBridge.ad ? qsTr("Advertisement") : (PlayerBridge.track.title || qsTr("Nothing playing"))
            }
            ArtistLinks {
                Layout.alignment: Qt.AlignHCenter
                Layout.maximumWidth: art.side
                Layout.preferredWidth: Math.min(implicitWidth, art.side)
                Layout.preferredHeight: implicitHeight
                track: PlayerBridge.track
                pixelSize: Theme.font.body
            }
            SeekBar {
                Layout.preferredWidth: art.side
                Layout.alignment: Qt.AlignHCenter
            }
            Item {
                Layout.preferredWidth: art.side
                Layout.preferredHeight: transport.height
                Layout.alignment: Qt.AlignHCenter
                Label {
                    anchors.left: parent.left
                    anchors.verticalCenter: parent.verticalCenter
                    role: "caption"
                    secondary: true
                    text: PlayerUi.formatTime(PlayerBridge.position)
                }
                IconButton {
                    anchors.right: transport.left
                    anchors.rightMargin: Theme.spacing.m
                    anchors.verticalCenter: parent.verticalCenter
                    visible: art.side >= 360
                    iconName: PlayerBridge.like === "dislike" ? "thumb-down-filled" : "thumb-down"
                    active: PlayerBridge.like === "dislike"
                    toolTip: qsTr("Dislike")
                    onClicked: PlayerBridge.toggleDislike()
                }
                TransportControls { id: transport; anchors.centerIn: parent }
                IconButton {
                    anchors.left: transport.right
                    anchors.leftMargin: Theme.spacing.m
                    anchors.verticalCenter: parent.verticalCenter
                    visible: art.side >= 360
                    iconName: PlayerBridge.like === "like" ? "thumb-up-filled" : "thumb-up"
                    active: PlayerBridge.like === "like"
                    toolTip: qsTr("Like")
                    onClicked: PlayerBridge.toggleLike()
                }
                Label {
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    role: "caption"
                    secondary: true
                    text: PlayerUi.formatTime(PlayerBridge.duration)
                }
            }
            Item { Layout.fillHeight: true }
        }
        }

        // --- Tabs ---
        ColumnLayout {
            Layout.fillHeight: true
            // The tabs take ~40% (320 to 560 px); the artwork side gets the rest. Explicitly not
            // filling: a layout fills by default when a child does (the list), which starved the art.
            Layout.fillWidth: false
            Layout.preferredWidth: Math.max(320, Math.min(560, root.width * 0.4))
            spacing: Theme.spacing.m
            TabBar {
                id: tabs
                Layout.fillWidth: true
                model: [qsTr("Up next"), qsTr("Lyrics"), qsTr("Related")]
                currentIndex: PlayerUi.nowPlayingTab
                onCurrentIndexChanged: PlayerUi.nowPlayingTab = currentIndex
            }
            Label {
                Layout.fillWidth: true
                visible: tabs.currentIndex === 0 && text !== ""
                role: "caption"
                secondary: true
                text: PlayerUi.contextLabel(PlayerBridge.queueContext)
            }
            StackLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                currentIndex: tabs.currentIndex

                QueueList { id: upNext }

                // Lyrics (8.4): the side panel. The view is a skin component; full screen reuses the same model.
                Loader {
                    id: panelLyrics
                    active: !PlayerUi.lyricsFullScreen
                    source: SkinManager.revision >= 0 ? SkinManager.componentUrl("LyricsView") : ""
                    onLoaded: root.wireLyricsView(item, false)
                }

                // Related: shelves of the track's related page, fetched once per track when shown.
                ListView {
                    id: relatedList
                    clip: true
                    spacing: Theme.spacing.xl
                    boundsBehavior: Flickable.StopAtBounds
                    model: RelatedModel {
                        id: related
                        videoId: PlayerBridge.videoId
                        active: root.visible && tabs.currentIndex === 2
                    }
                    delegate: Column {
                        id: shelf
                        required property var model
                        width: relatedList.width
                        spacing: Theme.spacing.s
                        ShelfCarousel {
                            visible: (shelf.model.cards || []).length > 0
                            width: shelf.width
                            artSize: 132
                            shelf: ({ title: shelf.model.title, strapline: shelf.model.strapline, moreBrowseId: "", cards: shelf.model.cards })
                            onCardOpened: (c) => {
                                if (c.videoId !== "" && (c.kind === "song" || c.kind === "video")) {
                                    EngineBridge.playTracks([{ videoId: c.videoId, title: c.title, thumbnail: c.thumbnail, artists: c.artists }], 0, c.title)
                                } else if (PlayerUi.router && PlayerUi.router.openCard(c)) {
                                    PlayerUi.nowPlayingOpen = false
                                }
                            }
                        }
                        Label {
                            visible: (shelf.model.cards || []).length === 0 && (shelf.model.tracks || []).length > 0
                            role: "title"
                            text: shelf.model.title
                        }
                        Repeater {
                            model: (shelf.model.tracks || []).slice(0, 10)
                            delegate: TrackRow {
                                required property var modelData
                                required property int index
                                width: shelf.width
                                track: modelData
                                showAlbum: false
                                onPlay: EngineBridge.playTracks(shelf.model.tracks, index, shelf.model.title)
                                onArtistClicked: (id) => PlayerUi.openArtist(id, "")
                            }
                        }
                    }
                    Column {
                        anchors.centerIn: parent
                        width: Math.min(parent.width, 340)
                        spacing: Theme.spacing.m
                        visible: relatedList.count === 0
                        Skeleton { visible: related.loading; width: parent.width; height: 24 }
                        Skeleton { visible: related.loading; width: parent.width * 0.7; height: 24 }
                        Label {
                            width: parent.width
                            visible: !related.loading
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                            secondary: true
                            text: related.error !== "" ? qsTr("Couldn't load related music: %1").arg(related.error)
                                                       : !PlayerBridge.hasTrack ? qsTr("Play something to see related music.")
                                                       : qsTr("Nothing related for this track.")
                        }
                        Button {
                            anchors.horizontalCenter: parent.horizontalCenter
                            visible: related.error !== ""
                            variant: "tonal"
                            text: qsTr("Retry")
                            onClicked: related.reload()
                        }
                    }
                }
            }
        }
    }

    // --- Full-screen lyrics (8.4.1) and the share editor (8.5) ---
    Loader {
        anchors.fill: parent
        z: 10
        active: PlayerUi.lyricsFullScreen
        source: SkinManager.revision >= 0 ? SkinManager.componentUrl("LyricsView") : ""
        onLoaded: root.wireLyricsView(item, true)
    }
    Loader {
        anchors.fill: parent
        z: 11
        active: PlayerUi.lyricsShareOpen
        sourceComponent: SharePanel {
            lines: lyricsModel.selectedLines
            title: PlayerBridge.track.title || ""
            artist: PlayerBridge.track.artistsText || ""
            artSource: PlayerBridge.track.thumbnail ? EngineBridge.artUrl(PlayerBridge.track.thumbnail, 544) : ""
            paletteDark: palette.dark
            paletteVibrant: palette.vibrant
            paletteMuted: palette.muted
            paletteDominant: palette.dominant
            focus: true
            onClosed: PlayerUi.lyricsShareOpen = false
        }
        focus: active
    }
}
