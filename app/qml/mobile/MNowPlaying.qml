import QtQuick
import YtmDesktop

// Now Playing on the phone (14.6.5, MOBILE_UX.md "Now Playing (full screen)"): a full-screen layer
// that grows out of the mini player. `openness` (0 closed, 1 open) follows the mini player's
// upward drag and the open / close animation.
//
// Portrait: the artwork (swipe it left / right to skip), the title with like and dislike, the
// seek bar with elapsed and remaining time, shuffle / previous / play / next / repeat, a lyrics
// card (tap for full-screen lyrics) and the "Up next" strip at the foot (tap or drag it up for
// the queue sheet). Landscape on a phone (compact height): artwork left, controls right, and the
// queue and lyrics as buttons. A swipe down anywhere off the seek bar collapses it (it follows
// the finger), as do the collapse button and Back. Big targets low on the screen, rare ones high
// (collapse, ⋮). The background takes the artwork's colour (PaletteExtractor, as on the desktop),
// or the theme's accent when there is no artwork.
FocusScope {
    id: root
    property var player: null
    property real topInset: 0
    property real bottomInset: 0
    property real sideMargin: 16
    /** The mini player's drag while it is being pulled up (0 to 1). */
    property real pull: 0
    /** Predictive back (0 to 1): shrinks toward the mini player. */
    property real backProgress: 0
    property bool opened: false
    readonly property real openness: opened ? Math.max(0, 1 - dragDown / Math.max(1, height)) * (1 - backProgress * 0.15) : pull
    property real dragDown: 0
    property Item returnFocusTo: null

    /** Phone in landscape: artwork and controls side by side. */
    readonly property bool landscape: width > height && height < MTokens.compactMaxHeight
    /** The column the portrait layout uses (centred and capped on wide windows). */
    readonly property real columnWidth: Math.min(width - 2 * sideMargin, 560)
    readonly property alias lyrics: lyricsModel
    readonly property alias lyricsScreen: lyricsScreen
    readonly property alias artPalette: extractor
    /** The colour washed over the top: the artwork's, or the theme's accent. */
    readonly property color washColor: extractor.ready ? extractor.vibrant
                                        : player && player.tint !== undefined ? player.tint : Theme.accent
    readonly property bool darkTheme: Theme.background.hslLightness < 0.5

    signal queueRequested(Item origin)
    signal menuRequested(Item anchor)
    /** The sleep timer glyph was tapped (the shell opens the sleep timer sheet). */
    signal sleepTimerRequested(Item anchor)
    /** "Playing from …" was tapped. */
    signal contextRequested()
    /** The Jam / Connect pill was tapped ("jam" or "connect"). */
    signal sessionRequested(string kind)

    /** TalkBack and keyboards: everything the gestures do (ADR-0283). */
    readonly property var a11yActions: [
        { name: player && player.playing ? qsTr("Pause") : qsTr("Play"), run: () => root.player.togglePause() },
        { name: qsTr("Next"), run: () => root.skip(1) },
        { name: qsTr("Previous"), run: () => root.skip(-1) },
        { name: qsTr("Open queue"), run: () => root.queueRequested(peek) },
        { name: qsTr("Open lyrics"), run: () => root.openLyrics() },
        { name: qsTr("Collapse player"), run: () => root.dismiss() }
    ]

    function open(origin) {
        if (!player || !player.hasTrack)
            return
        returnFocusTo = origin || null
        dragDown = 0
        opened = true
        MOverlays.push(root)
        MobilePlatform.haptic("gestureEnd")
        Qt.callLater(() => { if (root.opened) collapse.forceActiveFocus(Qt.PopupFocusReason) })
    }
    function dismiss() {
        if (!opened)
            return
        lyricsScreen.dismiss()
        opened = false
        dragDown = 0
        backProgress = 0
        MOverlays.remove(root)
        if (returnFocusTo && returnFocusTo.visible)
            returnFocusTo.forceActiveFocus(Qt.OtherFocusReason)
    }
    /** Skips (1 next, -1 previous) with the slide the artwork swipe gives. */
    function skip(direction) {
        if (!player)
            return
        if (direction > 0)
            player.next()
        else
            player.previous()
        artSlideOut.to = -direction * artHolder.width * 0.6
        artSnap.restart()
    }
    function openLyrics() { lyricsScreen.open(lyricsCard.visible ? lyricsCard : lyricsButton) }
    function seek(ms) {
        if (!player)
            return
        player.seek(ms)
        lyricsModel.resync(ms)
    }

    anchors.fill: parent
    // Not remove(this): touching an object mid-destruction from JS asserts; prune once it's gone.
    Component.onDestruction: if (opened) Qt.callLater(MOverlays.prune)
    visible: panel.y < height - 1
    z: 90
    Keys.onEscapePressed: event => { root.dismiss(); event.accepted = true }
    Keys.onSpacePressed: if (root.player) root.player.togglePause()

    PaletteExtractor { id: extractor; source: root.player && root.player.thumbnail ? root.player.thumbnail : "" }

    // One lyrics model for the card and the full-screen view, fetched once per track and only
    // while Now Playing is open.
    LyricsModel {
        id: lyricsModel
        videoId: root.player ? root.player.videoId : ""
        playing: root.player ? root.player.playing : false
        active: root.opened && root.player !== null && root.player.hasTrack
        // The preview's stand-in player has no engine clock: pin the lyrics to its playhead.
        previewPositionMs: root.player && root.player.lyricsFollowPosition ? root.player.position : -1
        onVideoIdChanged: Qt.callLater(root.loadOwnLyrics)
    }
    /** The demo player brings its own lyrics (the real one is fetched by the model). */
    function loadOwnLyrics() {
        if (!player || player.lyrics === undefined || lyricsModel.videoId === "")
            return
        lyricsModel.showDocument(player.lyrics ? player.lyrics : { lines: [] })
    }
    Component.onCompleted: Qt.callLater(loadOwnLyrics)
    onPlayerChanged: Qt.callLater(loadOwnLyrics)
    // The lyrics clock: line-level only, so a few ticks a second (smoother while full screen).
    Timer {
        interval: lyricsScreen.opened ? 50 : 250
        repeat: true
        running: root.opened && lyricsModel.status === "ready" && lyricsModel.synced
        onTriggered: lyricsModel.tick()
    }
    // A new track while open is announced (Now Playing only, never in the background).
    Connections {
        target: root.player
        ignoreUnknownSignals: true
        function onTitleChanged() {
            if (root.opened && root.player.title !== "")
                root.Accessible.announce(qsTr("Now playing: %1 by %2").arg(root.player.title).arg(root.player.artistsText))
        }
    }

    Rectangle {
        id: panel
        objectName: "nowPlayingPanel"
        width: parent.width
        height: parent.height
        y: (1 - root.openness) * parent.height
        color: Theme.background
        radius: root.openness < 1 ? MTokens.sheetRadius * (1 - root.openness) : 0
        Accessible.role: Accessible.Dialog
        Accessible.name: qsTr("Now playing")
        Behavior on y {
            enabled: !down.active && !topDown.active && root.pull === 0
            NumberAnimation { duration: Theme.motion.panel; easing.type: Easing.BezierSpline; easing.bezierCurve: root.opened ? MTokens.emphasizedDecelerate : MTokens.emphasizedAccelerate }
        }
        // The artwork's colour washed over the top, fading into the theme's background.
        Rectangle {
            objectName: "nowPlayingWash"
            anchors.fill: parent
            radius: parent.radius
            gradient: Gradient {
                GradientStop { position: 0; color: Qt.tint(Theme.background, Qt.alpha(root.washColor, root.darkTheme ? 0.42 : 0.24)) }
                GradientStop { position: 0.65; color: Theme.background }
            }
        }
        MouseArea { anchors.fill: parent } // keeps taps off the pages under it

        // A downward swipe anywhere (off the seek bar) collapses it; it follows the finger.
        MVelocity { id: downSpeed }
        DragHandler {
            id: down
            target: null
            xAxis.enabled: false
            enabled: !body.interactive
            dragThreshold: MTokens.dragThreshold
            onTranslationChanged: if (active) root.followDown(translation.y)
            onActiveChanged: root.settleDown(active)
        }

        // Top bar: collapse, what it plays from, ⋮ (rare actions up here).
        Item {
            id: topBar
            y: root.topInset
            width: parent.width
            height: Math.max(MTokens.topAppBarHeight, contextLink.implicitHeight)
            MIconButton {
                id: collapse
                objectName: "nowPlayingCollapse"
                x: root.sideMargin - MTokens.space.m
                anchors.verticalCenter: parent.verticalCenter
                iconName: "chevron-down"
                text: qsTr("Collapse player")
                onClicked: root.dismiss()
            }
            MButton {
                id: contextLink
                objectName: "nowPlayingContext"
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, parent.width - 2 * (root.sideMargin + MTokens.touchTarget))
                variant: "text"
                contentColor: Theme.textSecondary
                enabled: root.player !== null && root.player.contextOpenable
                text: root.player && root.player.contextLabel !== "" ? root.player.contextLabel : qsTr("Now playing")
                Accessible.role: enabled ? Accessible.Link : Accessible.StaticText
                onClicked: root.contextRequested()
            }
            MIconButton {
                id: more
                objectName: "nowPlayingMore"
                anchors.right: parent.right
                anchors.rightMargin: root.sideMargin - MTokens.space.m
                anchors.verticalCenter: parent.verticalCenter
                iconName: "more"
                text: qsTr("More options")
                onClicked: root.menuRequested(more)
            }
            // The top bar always collapses with a swipe down, even while the body scrolls.
            DragHandler {
                id: topDown
                target: null
                xAxis.enabled: false
                dragThreshold: MTokens.dragThreshold
                onTranslationChanged: if (active) root.followDown(translation.y)
                onActiveChanged: root.settleDown(active)
            }
        }

        // The body: everything between the top bar and the Up next strip. It scrolls only when
        // the content doesn't fit (large fonts); otherwise the whole of it swipes down to collapse.
        Flickable {
            id: body
            objectName: "nowPlayingBody"
            anchors.top: topBar.bottom
            anchors.bottom: root.landscape ? parent.bottom : peek.top
            anchors.bottomMargin: root.landscape ? root.bottomInset : 0
            width: parent.width
            contentWidth: width
            contentHeight: root.landscape ? landscapeContent.height : content.height
            interactive: contentHeight > height + 1
            boundsBehavior: Flickable.StopAtBounds
            clip: interactive

            // --- Portrait ---
            Column {
                id: content
                visible: !root.landscape
                x: (body.width - width) / 2
                width: root.columnWidth
                spacing: MTokens.space.m
                topPadding: MTokens.space.s
                bottomPadding: MTokens.space.m
                /** Everything but the artwork, so the artwork gets what's left. */
                readonly property real controlsHeight: titleRow.height + seekSlot.height + transport.height + (pillSlot.visible ? pillSlot.height + spacing : 0)
                                                       + spacing * 3 + topPadding + bottomPadding
                readonly property real othersHeight: controlsHeight + (lyricsCard.visible ? lyricsCard.height + spacing : 0)
                readonly property real artSide: Math.max(Math.min(width, 160), Math.min(width, body.height - othersHeight))

                Item {
                    id: pillSlot
                    visible: pill.visible
                    width: parent.width
                    height: pill.implicitHeight
                }
                Item {
                    id: artSlot
                    width: parent.width
                    height: content.artSide
                }
                Item {
                    id: titleRow
                    width: parent.width
                    height: Math.max(MTokens.touchTarget, titles.implicitHeight)
                }
                Item {
                    id: seekSlot
                    width: parent.width
                    height: seekBar.implicitHeight
                }
                Item {
                    id: transport
                    width: parent.width
                    height: 72
                }
                MLyricsCard {
                    id: lyricsCard
                    objectName: "nowPlayingLyricsCard"
                    width: parent.width
                    lyrics: lyricsModel
                    // A third line only when the artwork still gets the full width.
                    lines: body.height - content.controlsHeight - content.spacing - heightFor(3) >= content.width ? 3 : 2
                    onClicked: root.openLyrics()
                }
            }

            // --- Landscape: artwork left, controls right ---
            Item {
                id: landscapeContent
                visible: root.landscape
                x: Math.max(root.sideMargin, MobilePlatform.insetLeft)
                width: body.width - x - Math.max(root.sideMargin, MobilePlatform.insetRight)
                height: Math.max(body.height, controlsColumn.implicitHeight + MTokens.space.s)
                readonly property real artSide: Math.max(120, Math.min(body.height - 2 * MTokens.space.s, width * 0.45))
                Item {
                    id: landscapeArtSlot
                    y: MTokens.space.s
                    width: landscapeContent.artSide
                    height: width
                }
                Column {
                    id: controlsColumn
                    anchors.left: landscapeArtSlot.right
                    anchors.leftMargin: MTokens.space.xl
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: MTokens.space.s
                    Item { id: landscapePillSlot; visible: pill.visible; width: parent.width; height: visible ? MTokens.touchTarget : 0 }
                    Item { id: landscapeTitleSlot; width: parent.width; height: titleRow.height }
                    Item { id: landscapeSeekSlot; width: parent.width; height: seekBar.implicitHeight }
                    Item { id: landscapeTransportSlot; width: parent.width; height: 72 }
                    Row {
                        anchors.horizontalCenter: parent.horizontalCenter
                        spacing: MTokens.space.s
                        MButton {
                            id: queueButton
                            objectName: "nowPlayingQueueButton"
                            variant: "tonal"
                            iconName: "queue"
                            text: qsTr("Up next")
                            onClicked: root.queueRequested(queueButton)
                        }
                        MButton {
                            id: lyricsButton
                            objectName: "nowPlayingLyricsButton"
                            variant: "tonal"
                            iconName: "lyrics"
                            text: qsTr("Lyrics")
                            onClicked: root.openLyrics()
                        }
                    }
                }
            }

            // The shared pieces, placed into whichever layout is showing (one instance each, so
            // their state survives a rotation).
            MSessionPill {
                id: pill
                objectName: "nowPlayingPill"
                parent: root.landscape ? landscapePillSlot : pillSlot
                anchors.horizontalCenter: parent.horizontalCenter
                onClicked: root.sessionRequested(kind)
            }
            Item {
                id: artHolder
                objectName: "nowPlayingArtHolder"
                parent: root.landscape ? landscapeArtSlot : artSlot
                anchors.centerIn: parent
                width: Math.min(parent.width, parent.height)
                height: width
                Accessible.role: Accessible.Graphic
                Accessible.name: qsTr("Artwork for %1. Swipe left or right to skip.").arg(root.player ? root.player.title : "")
                Accessible.onScrollLeftAction: root.skip(1)
                Accessible.onScrollRightAction: root.skip(-1)
                Accessible.onIncreaseAction: root.skip(1)
                Accessible.onDecreaseAction: root.skip(-1)
                readonly property var a11yActions: [
                    { name: qsTr("Next"), run: () => root.skip(1) },
                    { name: qsTr("Previous"), run: () => root.skip(-1) }
                ]
                MArtwork {
                    id: art
                    objectName: "nowPlayingArt"
                    width: parent.width
                    height: parent.height
                    radius: MTokens.radius.l
                    url: root.player ? root.player.thumbnail : ""
                    identity: root.player ? root.player.title : ""
                    tint: root.player && root.player.tint !== undefined ? root.player.tint : Theme.surfaceRaised
                    opacity: 1 - Math.min(1, Math.abs(x) / parent.width) * 0.6
                    // Paused, the art settles back a little (as on the desktop).
                    scale: !root.player || root.player.playing ? 1 : 0.92
                    Behavior on scale { NumberAnimation { duration: Theme.motion.slow; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.emphasizedDecelerate } }
                    Behavior on x { enabled: !artSwipe.active && !artSnap.running; NumberAnimation { duration: Theme.motion.fast; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.standard } }
                }
                MVelocity { id: artSpeed }
                DragHandler {
                    id: artSwipe
                    target: null
                    yAxis.enabled: false
                    dragThreshold: MTokens.dragThreshold
                    onActiveChanged: {
                        if (active) {
                            if (artSnap.running) {
                                artSnap.stop()
                                art.x = 0
                            }
                            return
                        }
                        const dx = art.x
                        const v = artSpeed.velocity()
                        if (dx < -artHolder.width * MTokens.completeFraction || v < -MTokens.flingVelocity) {
                            MobilePlatform.haptic("gestureEnd")
                            root.skip(1)
                        } else if (dx > artHolder.width * MTokens.completeFraction || v > MTokens.flingVelocity) {
                            MobilePlatform.haptic("gestureEnd")
                            root.skip(-1)
                        } else {
                            art.x = 0
                        }
                    }
                    onTranslationChanged: if (active) { art.x = translation.x; artSpeed.sample(translation.x) }
                }
                // The skip: out the way the swipe went, the new art in from the other side.
                SequentialAnimation {
                    id: artSnap
                    NumberAnimation { id: artSlideOut; target: art; property: "x"; duration: Theme.motion.fast; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.emphasizedAccelerate }
                    ScriptAction { script: art.x = -artSlideOut.to * 0.6 }
                    NumberAnimation { target: art; property: "x"; to: 0; duration: Theme.motion.normal; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.emphasizedDecelerate }
                }
            }
            // Title, artist, like and dislike.
            Item {
                id: titleHolder
                parent: root.landscape ? landscapeTitleSlot : titleRow
                anchors.fill: parent
                Column {
                    id: titles
                    anchors.left: parent.left
                    anchors.right: rating.left
                    anchors.rightMargin: MTokens.space.s
                    anchors.verticalCenter: parent.verticalCenter
                    MText {
                        objectName: "nowPlayingTitle"
                        width: parent.width
                        role: "title"
                        text: root.player ? root.player.title : ""
                        wrapMode: Text.Wrap
                        maximumLineCount: 2
                        Accessible.role: Accessible.Heading
                        Accessible.name: text
                        Accessible.ignored: false
                    }
                    MText {
                        objectName: "nowPlayingArtist"
                        width: parent.width
                        role: "body"
                        font.pixelSize: MTokens.fontSize("titleSmall")
                        lineHeight: MTokens.lineHeight("titleSmall")
                        secondary: true
                        text: root.player ? root.player.artistsText : ""
                        wrapMode: Text.Wrap
                        maximumLineCount: 2
                    }
                    // The sleep timer (14.8.3, MOBILE_UX.md): a moon and the time left while it runs.
                    Item {
                        id: sleepGlyph
                        objectName: "nowPlayingSleep"
                        readonly property bool running: root.player !== null && root.player.sleepTimerActive === true
                        readonly property string label: !running ? ""
                            : root.player.sleepTimerMode === "endOfTrack" ? qsTr("End of song")
                            : PlayerUi.formatTime(root.player.sleepTimerRemaining)
                        visible: running
                        width: sleepRow.width
                        height: running ? Math.max(MTokens.touchTarget * 0.75, sleepRow.height) : 0
                        Accessible.role: Accessible.Button
                        Accessible.name: root.player && root.player.sleepTimerMode === "endOfTrack"
                                         ? qsTr("Sleep timer: stops at the end of the song") : qsTr("Sleep timer: %1 left").arg(label)
                        Accessible.onPressAction: root.sleepTimerRequested(sleepGlyph)
                        Row {
                            id: sleepRow
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: MTokens.space.xs
                            Icon {
                                anchors.verticalCenter: parent.verticalCenter
                                name: "sleep-timer"
                                size: 16
                                color: Theme.accent
                            }
                            MText {
                                objectName: "nowPlayingSleepText"
                                anchors.verticalCenter: parent.verticalCenter
                                role: "body"
                                secondary: true
                                text: sleepGlyph.label
                            }
                        }
                        TapHandler { onTapped: root.sleepTimerRequested(sleepGlyph) }
                    }
                }
                Row {
                    id: rating
                    anchors.right: parent.right
                    anchors.rightMargin: -MTokens.space.m
                    anchors.verticalCenter: parent.verticalCenter
                    MIconButton {
                        id: likeButton
                        objectName: "nowPlayingLike"
                        readonly property bool on: root.player !== null && root.player.like === "like"
                        iconName: on ? "thumb-up-filled" : "thumb-up"
                        selected: on
                        text: qsTr("Like")
                        Accessible.role: Accessible.CheckBox
                        Accessible.checkable: true
                        Accessible.checked: on
                        onClicked: { root.player.toggleLike(); MobilePlatform.haptic("confirm") }
                    }
                    MIconButton {
                        objectName: "nowPlayingDislike"
                        readonly property bool on: root.player !== null && root.player.like === "dislike"
                        iconName: on ? "thumb-down-filled" : "thumb-down"
                        selected: on
                        text: qsTr("Dislike")
                        Accessible.role: Accessible.CheckBox
                        Accessible.checkable: true
                        Accessible.checked: on
                        onClicked: { root.player.toggleDislike(); MobilePlatform.haptic("confirm") }
                    }
                }
            }
            MSeekBar {
                id: seekBar
                objectName: "nowPlayingSeek"
                parent: root.landscape ? landscapeSeekSlot : seekSlot
                width: parent.width
                position: root.player ? root.player.position : 0
                duration: root.player ? root.player.duration : 0
                seekable: root.player !== null && root.player.seekable
                onSeekRequested: ms => root.seek(ms)
            }
            // Shuffle, previous, play / pause, next, repeat.
            Row {
                id: transportRow
                objectName: "nowPlayingTransport"
                parent: root.landscape ? landscapeTransportSlot : transport
                anchors.centerIn: parent
                spacing: Math.max(0, Math.min(MTokens.space.xl, (parent.width - (2 * MTokens.touchTarget + 2 * 56 + 72)) / 4))
                MIconButton {
                    objectName: "nowPlayingShuffle"
                    anchors.verticalCenter: parent.verticalCenter
                    iconName: "shuffle"
                    selected: root.player !== null && root.player.shuffle
                    text: qsTr("Shuffle")
                    Accessible.role: Accessible.CheckBox
                    Accessible.checkable: true
                    Accessible.checked: selected
                    onClicked: {
                        root.player.toggleShuffle()
                        MobilePlatform.haptic(root.player.shuffle ? "toggleOn" : "toggleOff")
                    }
                }
                MIconButton {
                    objectName: "nowPlayingPrevious"
                    anchors.verticalCenter: parent.verticalCenter
                    iconName: "skip-previous"
                    iconSize: 32
                    visualSize: 56
                    text: qsTr("Previous")
                    onClicked: { root.skip(-1); MobilePlatform.haptic("virtualKey") }
                }
                MIconButton {
                    objectName: "nowPlayingPlayPause"
                    anchors.verticalCenter: parent.verticalCenter
                    variant: "filled"
                    iconName: root.player && root.player.playing ? "pause" : "play"
                    iconSize: 36
                    visualSize: 72
                    text: root.player && root.player.playing ? qsTr("Pause") : qsTr("Play")
                    onClicked: root.player.togglePause()
                    Spinner {
                        anchors.centerIn: parent
                        size: 80
                        visible: root.player !== null && root.player.loading === true
                    }
                }
                MIconButton {
                    objectName: "nowPlayingNext"
                    anchors.verticalCenter: parent.verticalCenter
                    iconName: "skip-next"
                    iconSize: 32
                    visualSize: 56
                    text: qsTr("Next")
                    onClicked: { root.skip(1); MobilePlatform.haptic("virtualKey") }
                }
                MIconButton {
                    objectName: "nowPlayingRepeat"
                    anchors.verticalCenter: parent.verticalCenter
                    readonly property string mode: root.player ? root.player.repeat : "off"
                    iconName: mode === "one" ? "repeat-one" : "repeat"
                    selected: mode !== "off"
                    text: mode === "all" ? qsTr("Repeat all") : mode === "one" ? qsTr("Repeat one") : qsTr("Repeat off")
                    onClicked: {
                        root.player.cycleRepeat()
                        MobilePlatform.haptic(root.player.repeat !== "off" ? "toggleOn" : "toggleOff")
                    }
                }
            }
        }

        // "Up next" at the foot (portrait): tap or drag up for the queue sheet.
        MUpNextPeek {
            id: peek
            objectName: "nowPlayingUpNext"
            visible: !root.landscape
            anchors.bottom: parent.bottom
            anchors.bottomMargin: root.bottomInset
            anchors.horizontalCenter: parent.horizontalCenter
            width: Math.min(parent.width, MTokens.sheetMaxWidth)
            track: root.player ? root.player.upNext : ({})
            onClicked: root.queueRequested(peek)
        }
        Rectangle { // the strip continues under the gesture bar
            visible: peek.visible
            anchors.top: peek.bottom
            anchors.bottom: parent.bottom
            anchors.horizontalCenter: parent.horizontalCenter
            width: peek.width
            color: Theme.surfaceRaised
        }
    }

    function followDown(dy) {
        dragDown = Math.max(0, dy)
        downSpeed.sample(dy)
    }
    function settleDown(active) {
        if (active)
            return
        if (dragDown > height * MTokens.completeFraction || downSpeed.velocity() > MTokens.flingVelocity)
            dismiss()
        else
            dragDown = 0
    }

    // Full-screen lyrics, over everything here.
    MLyricsScreen {
        id: lyricsScreen
        objectName: "lyricsScreen"
        lyrics: lyricsModel
        player: root.player
        topInset: root.topInset
        bottomInset: root.bottomInset
        sideMargin: root.sideMargin
        washColor: root.washColor
    }
}
