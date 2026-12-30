import QtQuick
import YtmDesktop

// The mini player (14.5.5, MOBILE_UX.md "Mini player"): 64 dp, 8 dp from the sides, docked above
// the navigation bar. Tap or swipe up opens Now Playing (it follows the finger: `expandDrag`);
// swipe left / right skips (the art and text follow, then snap); swipe down while paused dismisses
// it (the shell offers Undo); long-press opens the track's sheet. Every gesture has a twin:
// the Play/Pause and Next buttons, and `a11yActions` (ADR-0283) for TalkBack. The node reads
// "Now playing: title by artist".
Item {
    id: root
    /** The player shown (MPlayerSource or a stand-in with the same members). */
    property var player: MPlayerSource {}
    /** How far an upward drag has pulled Now Playing open (0 to 1); the shell follows it. */
    property real expandDrag: 0
    readonly property bool dragging: hDrag.active || vDrag.active
    property var a11yActions: [
        { name: player.playing ? qsTr("Pause") : qsTr("Play"), run: () => root.player.togglePause() },
        { name: qsTr("Next"), run: () => root.skip(1) },
        { name: qsTr("Previous"), run: () => root.skip(-1) },
        { name: qsTr("Open queue"), run: () => root.queueRequested() },
        { name: qsTr("Dismiss"), run: () => root.dismissRequested() }
    ]

    signal expandRequested()
    signal queueRequested()
    signal dismissRequested()
    signal menuRequested(Item anchor)

    /** Skips (1 next, -1 previous) with the slide the swipe would give. */
    function skip(direction) {
        if (direction > 0)
            player.next()
        else
            player.previous()
        slideOut.to = -direction * card.width * 0.5
        snap.restart()
    }

    // 64 dp, taller only when big fonts need it (two lines at 200 % don't fit in 64).
    readonly property real cardHeight: Math.max(MTokens.miniPlayerHeight, texts.implicitHeight + 2 * MTokens.space.s)
    implicitHeight: cardHeight
    visible: player.hasTrack
    Accessible.role: Accessible.Button
    Accessible.name: qsTr("Now playing: %1 by %2").arg(player.title).arg(player.artistsText)
    Accessible.description: qsTr("Double-tap to open player")
    Accessible.onPressAction: root.expandRequested()
    Accessible.onScrollLeftAction: root.skip(1)
    Accessible.onScrollRightAction: root.skip(-1)
    Accessible.onIncreaseAction: root.skip(1)
    Accessible.onDecreaseAction: root.skip(-1)
    activeFocusOnTab: true
    Keys.onReturnPressed: root.expandRequested()
    Keys.onSpacePressed: root.player.togglePause()

    Rectangle {
        id: card
        objectName: "miniPlayerCard"
        width: parent.width
        height: root.cardHeight
        y: Math.max(-MTokens.space.l, Math.min(vDrag.active && vDrag.translation.y > 0 ? vDrag.translation.y * (root.player.playing ? 0.15 : 1) : 0, height))
        radius: MTokens.miniPlayerRadius
        color: Qt.tint(Theme.background, Theme.surfaceRaised)
        border.width: 1
        border.color: Theme.hairline
        opacity: 1 - Math.max(0, y) / height * 0.8
        clip: true
        Behavior on y { enabled: !vDrag.active; NumberAnimation { duration: Theme.motion.fast } }

        MStateLayer { radius: parent.radius; pressed: tap.pressed }
        FocusRing { shown: root.activeFocus; radius: MTokens.miniPlayerRadius + 3 }

        // Art and text move with a horizontal swipe; the buttons stay.
        Item {
            id: track
            objectName: "miniPlayerTrack"
            width: parent.width - buttons.width
            height: parent.height
            opacity: 1 - Math.min(1, Math.abs(x) / (card.width * 0.5)) * 0.7
            // Springs back when a swipe falls short (the skip snap animates on its own).
            Behavior on x { enabled: !hDrag.active && !snap.running; NumberAnimation { duration: Theme.motion.fast; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.standard } }
            MArtwork {
                id: art
                x: MTokens.space.s
                anchors.verticalCenter: parent.verticalCenter
                width: MTokens.miniArtwork
                height: MTokens.miniArtwork
                radius: MTokens.radius.s
                url: root.player.thumbnail
                identity: root.player.title
                tint: root.player.tint !== undefined ? root.player.tint : Theme.surfaceRaised
            }
            Column {
                id: texts
                anchors.left: art.right
                anchors.leftMargin: MTokens.space.m
                anchors.right: parent.right
                anchors.rightMargin: MTokens.space.xs
                anchors.verticalCenter: parent.verticalCenter
                MText { objectName: "miniTitle"; width: parent.width; role: "titleSmall"; text: root.player.title }
                MText { objectName: "miniArtist"; width: parent.width; role: "caption"; secondary: true; text: root.player.artistsText }
            }
        }
        Row {
            id: buttons
            anchors.right: parent.right
            anchors.rightMargin: MTokens.space.xs
            anchors.verticalCenter: parent.verticalCenter
            MIconButton {
                id: playButton
                objectName: "miniPlayPause"
                iconName: root.player.playing ? "pause" : "play"
                text: root.player.playing ? qsTr("Pause") : qsTr("Play")
                onClicked: root.player.togglePause()
                Spinner {
                    anchors.centerIn: parent
                    size: 40
                    visible: root.player.loading === true
                }
            }
            MIconButton {
                objectName: "miniNext"
                iconName: "skip-next"
                text: qsTr("Next")
                onClicked: root.skip(1)
            }
        }
        // 2 dp progress along the bottom edge; not interactive (seeking is on Now Playing).
        Rectangle {
            anchors.bottom: parent.bottom
            anchors.left: parent.left
            anchors.leftMargin: MTokens.miniPlayerRadius / 2
            anchors.right: parent.right
            anchors.rightMargin: MTokens.miniPlayerRadius / 2
            height: 2
            color: Theme.divider
            Accessible.ignored: true
            Rectangle {
                objectName: "miniProgress"
                width: parent.width * Math.max(0, Math.min(1, root.player.progress))
                height: parent.height
                color: Theme.accent
            }
        }

        TapHandler {
            id: tap
            gesturePolicy: TapHandler.ReleaseWithinBounds
            onTapped: (point) => {
                if (point.position.x < card.width - buttons.width)
                    root.expandRequested()
            }
            onLongPressed: {
                MobilePlatform.haptic("longPress")
                root.menuRequested(root)
            }
        }
        DragHandler {
            id: hDrag
            target: null
            xAxis.enabled: true
            yAxis.enabled: false
            dragThreshold: MTokens.dragThreshold
            property bool fromEdge: false
            onActiveChanged: {
                if (active) {
                    // A new swipe during the last one's snap starts from rest.
                    if (snap.running) {
                        snap.stop()
                        track.x = 0
                    }
                    const p = card.mapToItem(null, centroid.pressPosition.x, 0)
                    const w = card.Window.window ? card.Window.window.width : 1e6
                    fromEdge = p.x < MTokens.edgeExclusion || p.x > w - MTokens.edgeExclusion
                    return
                }
                if (fromEdge) {
                    track.x = 0
                    return
                }
                const dx = track.x
                const v = hSpeed.velocity()
                if (dx < -card.width * MTokens.completeFraction || v < -MTokens.flingVelocity)
                    root.skip(1)
                else if (dx > card.width * MTokens.completeFraction || v > MTokens.flingVelocity)
                    root.skip(-1)
                else
                    track.x = 0
            }
            onTranslationChanged: if (active && !fromEdge) { track.x = translation.x; hSpeed.sample(translation.x) }
        }
        MVelocity { id: hSpeed }
        MVelocity { id: vSpeed }
        DragHandler {
            id: vDrag
            target: null
            xAxis.enabled: false
            yAxis.enabled: true
            dragThreshold: MTokens.dragThreshold
            property real lastDy: 0
            onTranslationChanged: {
                if (!active)
                    return
                lastDy = translation.y
                vSpeed.sample(translation.y)
                root.expandDrag = Math.max(0, -translation.y) / Math.max(1, root.Window.window ? root.Window.window.height * 0.6 : 600)
            }
            onActiveChanged: {
                if (active)
                    return
                const v = vSpeed.velocity()
                const progress = root.expandDrag
                root.expandDrag = 0
                if (progress > MTokens.completeFraction || v < -MTokens.flingVelocity) {
                    root.expandRequested()
                } else if (!root.player.playing && (lastDy > card.height * 0.5 || v > MTokens.flingVelocity)) {
                    root.dismissRequested()
                }
            }
        }
    }
    // The skip snap: out the way the swipe went, back in from the other side.
    SequentialAnimation {
        id: snap
        NumberAnimation { id: slideOut; target: track; property: "x"; duration: Theme.motion.fast; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.emphasizedAccelerate }
        ScriptAction { script: track.x = -slideOut.to * 0.6 }
        NumberAnimation { target: track; property: "x"; to: 0; duration: Theme.motion.normal; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.emphasizedDecelerate }
    }
}
