pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Window
import YtmDesktop

// Now Playing (7.2): large artwork on a background tinted from the artwork's palette and the
// track with links; tabs Up next (the queue), Lyrics and Related (watch-next related shelves,
// loaded only when the tab is shown). Seek, transport and like stay in the player bar below,
// which is always visible, so they are not repeated here.
Rectangle {
    id: root
    color: Theme.background
    clip: true
    // Under full-screen lyrics nothing here can be seen: out of the Tab order (the layer is
    // parented to the window, so it stays enabled).
    enabled: !PlayerUi.lyricsImmersive

    /** The track shown (the player's; tests may set their own). */
    property var track: PlayerBridge.track
    /** Full-screen lyrics switch the window itself to full screen (off in tests). */
    property bool fullScreenControlsWindow: true
    /** The lyrics model (tests drive it with showDocument). */
    readonly property alias lyricsModel: lyricsModel
    /** The full-screen lyrics layer, once built (null before first use). */
    readonly property alias fullScreenLayer: fullScreenLoader.item
    /** The side panel's LyricsView, or null (unloaded while full screen covers the window). */
    readonly property alias panelLyricsView: panelLyrics.item
    /** The open card editor, or null. */
    readonly property alias sharePanel: shareLoader.item

    PaletteExtractor { id: palette; source: root.track.thumbnail || "" }

    // One lyrics model for the side panel, full screen and the share editor: fetched once per
    // track, and only while lyrics are on screen (8.4).
    LyricsModel {
        id: lyricsModel
        videoId: PlayerBridge.videoId
        playing: PlayerBridge.playing
        active: root.visible && (tabs.selectedIndex === 1 || PlayerUi.lyricsFullScreen)
    }

    /** Hands a LyricsView (built-in or a skin's) the model and the palette. */
    function wireLyricsView(item, fullScreen) {
        item.lyrics = lyricsModel
        item.fullScreen = fullScreen
        item.paletteSource = palette
        // Full screen, the lyrics sit in the acrylic card over the layer's own background.
        if (fullScreen && "showBackdrop" in item)
            item.showBackdrop = false
        item.fullScreenToggled.connect(root.toggleFullScreenLyrics)
    }
    /** Enters or leaves full-screen lyrics (the lyrics button, F11). */
    function toggleFullScreenLyrics() {
        if (!PlayerUi.lyricsFullScreen)
            PlayerUi.nowPlayingTab = 1 // the card grows out of the Lyrics tab, and shrinks back into it
        PlayerUi.lyricsFullScreen = !PlayerUi.lyricsFullScreen
    }
    /** What the card editor gets: a copy of the selection, track and palette (ADR-0179). */
    function shareSnapshot() {
        return {
            lines: lyricsModel.selectedLines,
            title: root.track.title || "",
            artist: root.track.artistsText || "",
            artSource: root.track.thumbnail ? EngineBridge.artUrl(root.track.thumbnail, 544) : "",
            paletteDark: palette.dark,
            paletteVibrant: palette.vibrant,
            paletteMuted: palette.muted,
            paletteDominant: palette.dominant
        }
    }

    /**
     * What this full-screen surface draws behind itself (UI polish 2026-11-27, ADR-0161):
     * "visualizer" or "cover" (Settings > Visualizer > Full-screen background), or the palette
     * wash when the visualizer is off (or in high contrast).
     */
    readonly property string backgroundMode: {
        if (AppSettings.revision < 0)
            return "palette"
        if (AppSettings.value("visualizer.fullscreen_background") === "cover")
            return "cover"
        return AppSettings.value("visualizer.enabled") === true && !A11y.highContrast ? "visualizer" : "palette"
    }
    /** The background layers (tests look inside): a cross-fade on every switch (ADR-0189). */
    readonly property alias background: backgroundLayers
    FullScreenBackground {
        id: backgroundLayers
        anchors.fill: parent
        mode: root.backgroundMode
        // Paused while full-screen lyrics cover the window (they draw their own background).
        running: root.visible && !PlayerUi.lyricsImmersive
        paletteSource: palette
        coverUrl: PlayerBridge.track.thumbnail || ""
        // Palette wash: the artwork's dark tone at the top fading into the theme background.
        paletteComponent: Rectangle {
            opacity: palette.ready ? 1 : 0
            Behavior on opacity { NumberAnimation { duration: Theme.motion.normal } }
            gradient: Gradient {
                GradientStop { position: 0.0; color: palette.dark }
                GradientStop { position: 1.0; color: Theme.background }
            }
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

    // Visualizer or cover art behind (ADR-0189): the top corner over the artwork side, level with
    // the close button (next to it, it would sit on the tab labels).
    BackgroundToggle {
        id: bgToggle
        anchors.left: parent.left
        anchors.leftMargin: Theme.spacing.l
        anchors.verticalCenter: closeButton.verticalCenter
        z: 2
    }
    /** The background switch (tests). */
    readonly property alias backgroundToggle: bgToggle
    IconButton {
        id: closeButton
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
                readonly property real side: Math.max(160, Math.min(left.width, root.height - 200, 560))
                Layout.preferredWidth: side
                Layout.preferredHeight: side
                Layout.alignment: Qt.AlignHCenter
                url: PlayerBridge.track.thumbnail || ""
                sizePx: 544
                radius: Theme.radius.l
                // Paused, the art settles back a little; playing, it comes forward (ADR-0150).
                scale: PlayerBridge.playing || !PlayerBridge.hasTrack ? 1 : 0.94
                Behavior on scale { NumberAnimation { duration: Theme.motion.slow; easing.type: Easing.OutBack } }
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
                // ADR-0188: the bar picks its first tab itself once every button exists; after that
                // it follows PlayerUi both ways (a Binding, so the bar's own pick doesn't break it).
                initialIndex: PlayerUi.nowPlayingTab
                onCurrentIndexChanged: if (populated) PlayerUi.nowPlayingTab = currentIndex
            }
            Binding { target: tabs; property: "currentIndex"; value: PlayerUi.nowPlayingTab; when: tabs.populated }
            Label {
                Layout.fillWidth: true
                visible: tabs.selectedIndex === 0 && text !== ""
                role: "caption"
                secondary: true
                text: PlayerUi.contextLabel(PlayerBridge.queueContext)
            }
            StackLayout {
                id: tabPages
                Layout.fillWidth: true
                Layout.fillHeight: true
                currentIndex: tabs.selectedIndex
                // The shown tab fades in (opacity only: the pages stay laid out).
                onCurrentIndexChanged: tabIn.restart()
                NumberAnimation { id: tabIn; target: tabPages; property: "opacity"; from: 0; to: 1; duration: Theme.motion.normal; easing.type: Easing.OutCubic }

                QueueList { id: upNext }

                // Lyrics (8.4): the side panel. The view is a skin component; full screen reuses the same model.
                // While full screen covers the window it is unloaded; the slot keeps its place,
                // and the card morphs out of and back into it.
                Loader {
                    id: panelLyrics
                    active: !PlayerUi.lyricsImmersive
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
                        active: root.visible && tabs.selectedIndex === 2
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

    // --- Full-screen lyrics (8.4.1, ADR-0177) and the share editor (8.5) ---
    // Built on first use, then kept so the exit can morph back. Parented to the window's content
    // item at z 9: above the title bar, the player bar and Now Playing (z 0), below Main.qml's
    // toasts (10) and menus (20).
    Loader {
        id: fullScreenLoader
        property bool everOpened: false
        parent: root.Window.contentItem !== null ? root.Window.contentItem : root
        anchors.fill: parent
        z: 9
        active: PlayerUi.lyricsFullScreen || everOpened
        sourceComponent: FullScreenLyrics {
            open: PlayerUi.lyricsFullScreen
            originItem: panelLyrics
            backgroundMode: root.backgroundMode
            paletteSource: palette
            controlWindow: root.fullScreenControlsWindow
            lyricsViewUrl: SkinManager.revision >= 0 ? SkinManager.componentUrl("LyricsView") : ""
            onExitRequested: PlayerUi.lyricsFullScreen = false
        }
        onLoaded: {
            everOpened = true
            // The card's LyricsView may already exist (built with the layer), and is rebuilt per entry.
            if (item.lyricsView)
                root.wireLyricsView(item.lyricsView, true)
            item.lyricsLoaded.connect(() => root.wireLyricsView(item.lyricsView, true))
        }
    }
    Binding {
        target: PlayerUi
        property: "lyricsImmersive"
        value: fullScreenLoader.item !== null && fullScreenLoader.item.covering
    }
    Connections {
        target: PlayerUi
        // Back from full screen: focus returns to Now Playing (the layer is hidden).
        function onLyricsFullScreenChanged() { if (!PlayerUi.lyricsFullScreen && root.visible) root.forceActiveFocus() }
    }
    Shortcut {
        sequence: "F11"
        // Enters here; the layer has its own F11 to leave while it covers the window (this item is disabled then).
        enabled: PlayerUi.nowPlayingOpen && !PlayerUi.lyricsShareOpen && !PlayerUi.lyricsImmersive
        onActivated: root.toggleFullScreenLyrics()
    }
    // The card editor (ADR-0179): given a snapshot when it opens, never bound to the player.
    // Over the full-screen layer while that is up.
    Loader {
        id: shareLoader
        parent: PlayerUi.lyricsFullScreen && root.Window.contentItem !== null ? root.Window.contentItem : root
        anchors.fill: parent
        z: 11
        active: PlayerUi.lyricsShareOpen
        sourceComponent: SharePanel {
            focus: true
            onClosed: PlayerUi.lyricsShareOpen = false
        }
        onLoaded: item.snapshot(root.shareSnapshot())
        focus: active
    }
}
