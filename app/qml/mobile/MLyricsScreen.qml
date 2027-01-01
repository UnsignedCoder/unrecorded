import QtQuick
import YtmDesktop

// Full-screen lyrics on the phone (14.6.5, MOBILE_UX.md "Lyrics (full screen)"): big type
// (Headline Small, 24 sp, scaled with the user's font size), the active line held at 35 % from
// the top while synced lyrics play, past and future lines dimmed. Tap a line to seek to it.
// Scrolling by hand pauses the follow and shows "Back to current line". Plain lyrics scroll
// freely with no highlight. Reduced motion: the follow jumps instead of gliding.
// It opens over Now Playing; the collapse button, a swipe down on the top bar and Back close it.
FocusScope {
    id: root
    /** The LyricsModel Now Playing owns (one fetch for the card and this screen). */
    property var lyrics: null
    property var player: null
    property real topInset: 0
    property real bottomInset: 0
    property real sideMargin: 16
    /** The artwork's colour, washed over the top. */
    property color washColor: Theme.accent
    property bool opened: false
    /** Predictive back (0 to 1). */
    property real backProgress: 0
    property Item returnFocusTo: null
    /** The user scrolled: the follow is paused and "Back to current line" shows. */
    property bool manualScroll: false
    property real dragDown: 0

    readonly property bool ready: lyrics !== null && lyrics.status === "ready"
    readonly property bool synced: ready && lyrics.synced
    /** Where the active line sits (fraction of the list's height from its top). */
    readonly property real anchorFraction: 0.35
    readonly property alias list: list

    function open(origin) {
        returnFocusTo = origin || null
        manualScroll = false
        dragDown = 0
        opened = true
        MOverlays.push(root)
        settle.restart()
        Qt.callLater(() => { if (root.opened) closeButton.forceActiveFocus(Qt.PopupFocusReason) })
    }
    function dismiss() {
        if (!opened)
            return
        opened = false
        backProgress = 0
        dragDown = 0
        MOverlays.remove(root)
        if (returnFocusTo && returnFocusTo.visible)
            returnFocusTo.forceActiveFocus(Qt.OtherFocusReason)
    }
    /** Scrolls so the active line sits at anchorFraction (animated unless motion is off). */
    function scrollToActive(animated) {
        if (!synced)
            return
        const i = lyrics.lineIndex
        let target = list.originY
        if (i >= 0) {
            const item = list.itemAtIndex(i)
            if (!item) {
                list.positionViewAtIndex(i, ListView.Center)
                return
            }
            target = item.y + item.height / 2 - list.height * anchorFraction
        }
        const maxY = list.originY + Math.max(0, list.contentHeight - list.height)
        target = Math.max(list.originY, Math.min(maxY, target))
        follow.stop()
        if (!animated || Theme.motion.slow === 0) {
            list.contentY = target
            return
        }
        follow.from = list.contentY
        follow.to = target
        follow.start()
    }
    function backToCurrent() {
        manualScroll = false
        scrollToActive(true)
    }
    /** Tap a line: seek there (synced lyrics only). */
    function seekToLine(row) {
        const target = lyrics ? lyrics.seekTarget(row) : -1
        if (target < 0 || !player)
            return
        MobilePlatform.haptic("virtualKey")
        player.seek(target)
        lyrics.resync(target)
        backToCurrent()
    }

    anchors.fill: parent
    Component.onDestruction: {
        MobilePlatform.keepScreenOnFor("lyrics", false)
        if (opened)
            Qt.callLater(MOverlays.prune)
    }
    visible: opened || panel.opacity > 0
    // Full-screen lyrics keep the screen on while the song plays (ADR-0325), like a karaoke screen.
    readonly property bool keepsScreenOn: opened && player !== null && player.playing === true
    onKeepsScreenOnChanged: MobilePlatform.keepScreenOnFor("lyrics", keepsScreenOn)
    z: 95
    Keys.onEscapePressed: event => { root.dismiss(); event.accepted = true }

    Connections {
        target: root.lyrics
        function onCursorChanged() {
            if (root.opened && !root.manualScroll)
                root.scrollToActive(true)
        }
        function onStatusChanged() {
            root.manualScroll = false
            settle.restart()
        }
    }
    // Re-place the active line once layout has settled (open, resize, new lyrics).
    Timer { id: settle; interval: 0; onTriggered: root.scrollToActive(false) }
    onWidthChanged: if (!manualScroll) settle.restart()
    onHeightChanged: if (!manualScroll) settle.restart()

    Rectangle {
        id: panel
        objectName: "lyricsPanel"
        width: parent.width
        height: parent.height
        y: root.opened ? root.dragDown + root.backProgress * 64 : parent.height * 0.08
        opacity: root.opened ? 1 - root.backProgress * 0.3 : 0
        color: Theme.background
        Accessible.role: Accessible.Dialog
        Accessible.name: qsTr("Lyrics")
        Behavior on opacity { NumberAnimation { duration: Theme.motion.normal } }
        Behavior on y {
            enabled: !down.active
            NumberAnimation { duration: Theme.motion.normal; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.emphasizedDecelerate }
        }
        gradient: Gradient {
            GradientStop { position: 0; color: Qt.tint(Theme.background, Qt.alpha(root.washColor, 0.5)) }
            GradientStop { position: 0.7; color: Theme.background }
        }
        MouseArea { anchors.fill: parent } // keeps taps off Now Playing under it

        // Top bar: close, the song.
        Item {
            id: topBar
            y: root.topInset
            width: parent.width
            height: Math.max(MTokens.topAppBarHeight, heading.implicitHeight + MTokens.space.s)
            MIconButton {
                id: closeButton
                objectName: "lyricsClose"
                x: root.sideMargin - MTokens.space.m
                anchors.verticalCenter: parent.verticalCenter
                iconName: "chevron-down"
                text: qsTr("Close lyrics")
                onClicked: root.dismiss()
            }
            Column {
                id: heading
                anchors.left: closeButton.right
                anchors.right: parent.right
                anchors.rightMargin: root.sideMargin + MTokens.touchTarget - MTokens.space.m
                anchors.verticalCenter: parent.verticalCenter
                MText {
                    width: parent.width
                    horizontalAlignment: Text.AlignHCenter
                    role: "titleSmall"
                    text: root.player ? root.player.title : ""
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    Accessible.role: Accessible.Heading
                    Accessible.name: qsTr("Lyrics: %1").arg(text)
                    Accessible.ignored: false
                }
                MText {
                    width: parent.width
                    horizontalAlignment: Text.AlignHCenter
                    role: "caption"
                    secondary: true
                    text: root.player ? root.player.artistsText : ""
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                }
            }
            MVelocity { id: downSpeed }
            DragHandler {
                id: down
                target: null
                xAxis.enabled: false
                dragThreshold: MTokens.dragThreshold
                onTranslationChanged: if (active) { root.dragDown = Math.max(0, translation.y); downSpeed.sample(translation.y) }
                onActiveChanged: {
                    if (active)
                        return
                    if (root.dragDown > root.height * MTokens.completeFraction || downSpeed.velocity() > MTokens.flingVelocity)
                        root.dismiss()
                    else
                        root.dragDown = 0
                }
            }
        }

        ListView {
            id: list
            objectName: "lyricsList"
            anchors.top: topBar.bottom
            anchors.bottom: bottomBar.top
            x: root.sideMargin
            width: parent.width - 2 * root.sideMargin
            clip: true
            model: root.ready ? root.lyrics : null
            boundsBehavior: Flickable.StopAtBounds
            spacing: MTokens.space.m
            Accessible.role: Accessible.List
            Accessible.name: qsTr("Lyrics")
            // Room above the first and below the last line, so either can reach the anchor.
            header: Item { width: 1; height: root.synced ? list.height * root.anchorFraction : MTokens.space.l }
            footer: Item {
                width: list.width
                height: attribution.implicitHeight + (root.synced ? list.height * (1 - root.anchorFraction) : MTokens.space.xxl)
                MText {
                    id: attribution
                    y: MTokens.space.xl
                    width: parent.width
                    role: "caption"
                    secondary: true
                    wrapMode: Text.Wrap
                    maximumLineCount: 3
                    text: root.lyrics ? root.lyrics.attribution : ""
                }
            }
            onMovementStarted: if (root.synced) { root.manualScroll = true; follow.stop() }
            NumberAnimation {
                id: follow
                target: list
                property: "contentY"
                duration: Theme.motion.slow
                easing.type: Easing.BezierSpline
                easing.bezierCurve: MTokens.emphasizedDecelerate
            }
            delegate: Item {
                id: line
                required property int index
                required property string text
                readonly property bool active: root.synced && index === root.lyrics.lineIndex
                readonly property bool past: root.synced && root.lyrics.lineIndex >= 0 && index < root.lyrics.lineIndex
                width: list.width
                // An empty line is a verse break: a short gap, not a tap target.
                height: text === "" ? MTokens.space.m : Math.max(MTokens.touchTarget, label.implicitHeight + MTokens.space.xs)
                activeFocusOnTab: root.synced && text !== ""
                Accessible.role: root.synced ? Accessible.Button : Accessible.StaticText
                Accessible.name: text
                Accessible.description: root.synced ? qsTr("Double-tap to play from here") : ""
                Accessible.ignored: text === ""
                Accessible.onPressAction: root.seekToLine(index)
                Keys.onReturnPressed: root.seekToLine(index)
                Keys.onEnterPressed: root.seekToLine(index)
                MText {
                    id: label
                    objectName: "lyricLine_" + line.index
                    width: parent.width
                    anchors.verticalCenter: parent.verticalCenter
                    role: "headlineSmall"
                    wrapMode: Text.Wrap
                    maximumLineCount: 6
                    elide: Text.ElideNone
                    text: line.text
                    color: line.active || !root.synced ? Theme.textPrimary : Theme.textSecondary
                    opacity: !root.synced || line.active ? 1 : line.past ? 0.45 : 0.7
                    Behavior on opacity { NumberAnimation { duration: Theme.motion.normal } }
                }
                FocusRing { anchors.fill: parent; shown: line.activeFocus; radius: MTokens.radius.s }
                TapHandler {
                    enabled: root.synced && line.text !== ""
                    onTapped: root.seekToLine(line.index)
                }
            }

            // Loading, none, error.
            Column {
                anchors.centerIn: parent
                width: parent.width
                spacing: MTokens.space.m
                visible: !root.ready
                Repeater {
                    model: root.lyrics && root.lyrics.status === "loading" ? 5 : 0
                    delegate: Rectangle {
                        required property int index
                        width: parent.width * (index % 2 === 0 ? 0.8 : 0.6)
                        height: MTokens.lineHeight("headlineSmall") - MTokens.space.s
                        radius: MTokens.radius.xs
                        color: Qt.alpha(Theme.textPrimary, 0.08)
                    }
                }
                MText {
                    objectName: "lyricsMessage"
                    width: parent.width
                    visible: text !== ""
                    horizontalAlignment: Text.AlignHCenter
                    role: "titleSmall"
                    secondary: true
                    wrapMode: Text.Wrap
                    maximumLineCount: 4
                    text: !root.lyrics ? ""
                          : root.lyrics.status === "none" ? qsTr("No lyrics for this song")
                          : root.lyrics.status === "error" ? qsTr("Couldn't load the lyrics")
                          : root.lyrics.status === "idle" ? qsTr("Play something to see its lyrics")
                          : ""
                }
                MButton {
                    anchors.horizontalCenter: parent.horizontalCenter
                    visible: root.lyrics !== null && root.lyrics.status === "error"
                    variant: "tonal"
                    text: qsTr("Retry")
                    onClicked: root.lyrics.reload()
                }
            }
        }

        // Lines fade out under the top bar instead of being cut (the colour matches the wash there).
        Rectangle {
            id: topFade
            anchors.top: list.top
            width: parent.width
            height: MTokens.space.xl
            readonly property color wash: Qt.tint(Theme.background, Qt.alpha(root.washColor, 0.5 * Math.max(0, 1 - y / Math.max(1, panel.height * 0.7))))
            gradient: Gradient {
                GradientStop { position: 0; color: topFade.wash }
                GradientStop { position: 1; color: Qt.alpha(topFade.wash, 0) }
            }
        }
        // Bottom: "Back to current line" (after a manual scroll) and play / pause, in thumb reach.
        Item {
            id: bottomBar
            anchors.bottom: parent.bottom
            anchors.bottomMargin: root.bottomInset
            width: parent.width
            height: MTokens.touchTarget + 2 * MTokens.space.s
            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.top
                height: MTokens.space.xl
                gradient: Gradient {
                    GradientStop { position: 0; color: Qt.alpha(Theme.background, 0) }
                    GradientStop { position: 1; color: Theme.background }
                }
            }
            Rectangle { anchors.fill: parent; anchors.bottomMargin: -root.bottomInset; color: Theme.background }
            MButton {
                objectName: "lyricsBackToCurrent"
                x: root.sideMargin
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, parent.width - playButton.width - 2 * root.sideMargin - MTokens.space.s)
                visible: root.synced && root.manualScroll
                variant: "tonal"
                iconName: "arrow-forward"
                text: qsTr("Back to current line")
                onClicked: root.backToCurrent()
            }
            MIconButton {
                id: playButton
                objectName: "lyricsPlayPause"
                anchors.right: parent.right
                anchors.rightMargin: root.sideMargin - MTokens.space.xs
                anchors.verticalCenter: parent.verticalCenter
                variant: "filled"
                visualSize: MTokens.touchTarget
                iconName: root.player && root.player.playing ? "pause" : "play"
                text: root.player && root.player.playing ? qsTr("Pause") : qsTr("Play")
                onClicked: root.player.togglePause()
            }
        }
    }
}
