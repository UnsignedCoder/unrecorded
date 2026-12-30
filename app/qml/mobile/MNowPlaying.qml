import QtQuick
import YtmDesktop

// Now Playing (14.5.5 container; its full content is 14.6.4): a full-screen layer that grows
// out of the mini player. `openness` (0 closed, 1 open) follows the mini player's upward drag
// and the open / close animation; a downward drag on it, the collapse button and Back close it.
// Big targets low on the screen (controls), rare ones high (⋮, collapse).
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

    signal queueRequested()
    signal menuRequested(Item anchor)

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
        opened = false
        dragDown = 0
        backProgress = 0
        MOverlays.remove(root)
        if (returnFocusTo && returnFocusTo.visible)
            returnFocusTo.forceActiveFocus(Qt.OtherFocusReason)
    }

    anchors.fill: parent
    // Not remove(this): touching an object mid-destruction from JS asserts; prune once it's gone.
    Component.onDestruction: if (opened) Qt.callLater(MOverlays.prune)
    visible: panel.y < height - 1
    z: 90
    Keys.onEscapePressed: event => { root.dismiss(); event.accepted = true }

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
            enabled: !down.active && root.pull === 0
            NumberAnimation { duration: Theme.motion.panel; easing.type: Easing.BezierSpline; easing.bezierCurve: root.opened ? MTokens.emphasizedDecelerate : MTokens.emphasizedAccelerate }
        }
        // Wash of the track's colour behind everything.
        Rectangle {
            anchors.fill: parent
            radius: parent.radius
            gradient: Gradient {
                GradientStop { position: 0; color: Qt.alpha(root.player && root.player.tint !== undefined ? root.player.tint : Theme.accent, 0.45) }
                GradientStop { position: 0.6; color: "transparent" }
            }
        }
        MouseArea { anchors.fill: parent } // keeps taps off the pages under it

        // Top bar: collapse, the source, ⋮ (rare actions up here).
        Item {
            id: topBar
            y: root.topInset
            width: parent.width
            height: MTokens.topAppBarHeight
            MIconButton {
                id: collapse
                objectName: "nowPlayingCollapse"
                x: root.sideMargin - MTokens.space.m
                anchors.verticalCenter: parent.verticalCenter
                iconName: "chevron-down"
                text: qsTr("Collapse player")
                onClicked: root.dismiss()
            }
            MText {
                anchors.left: collapse.right
                anchors.right: more.left
                anchors.verticalCenter: parent.verticalCenter
                horizontalAlignment: Text.AlignHCenter
                role: "label"
                secondary: true
                text: qsTr("Now playing")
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
            MVelocity { id: downSpeed }
            // A downward drag anywhere on the top area closes it (it follows the finger).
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
        Flickable {
            id: body
            anchors.top: topBar.bottom
            anchors.bottom: parent.bottom
            anchors.bottomMargin: root.bottomInset
            width: parent.width
            contentHeight: content.height
            boundsBehavior: Flickable.StopAtBounds
            Column {
                id: content
                x: root.sideMargin
                width: body.width - 2 * root.sideMargin
                spacing: MTokens.space.l
                topPadding: MTokens.space.l
                bottomPadding: MTokens.space.l
                MArtwork {
                    objectName: "nowPlayingArt"
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: Math.min(parent.width, root.height * 0.42)
                    height: width
                    radius: MTokens.radius.m
                    url: root.player ? root.player.thumbnail : ""
                    identity: root.player ? root.player.title : ""
                    tint: root.player && root.player.tint !== undefined ? root.player.tint : Theme.surfaceRaised
                }
                Column {
                    width: parent.width
                    MText {
                        objectName: "nowPlayingTitle"
                        width: parent.width
                        role: "headlineSmall"
                        text: root.player ? root.player.title : ""
                        wrapMode: Text.Wrap
                        maximumLineCount: 2
                        Accessible.role: Accessible.Heading
                        Accessible.name: text
                        Accessible.ignored: false
                    }
                    MText {
                        width: parent.width
                        role: "titleSmall"
                        font.weight: Font.Normal
                        secondary: true
                        text: root.player ? root.player.artistsText : ""
                        wrapMode: Text.Wrap
                        maximumLineCount: 2
                    }
                }
                // Progress (seeking lands with 14.6.4); a slider for TalkBack already.
                Item {
                    width: parent.width
                    height: MTokens.touchTarget
                    Accessible.role: Accessible.ProgressBar
                    Accessible.name: qsTr("Progress")
                    Rectangle {
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width
                        height: 4
                        radius: 2
                        color: Theme.divider
                        Rectangle {
                            width: parent.width * Math.max(0, Math.min(1, root.player ? root.player.progress : 0))
                            height: parent.height
                            radius: 2
                            color: Theme.accent
                        }
                    }
                }
                Row {
                    anchors.horizontalCenter: parent.horizontalCenter
                    spacing: MTokens.space.xl
                    MIconButton {
                        anchors.verticalCenter: parent.verticalCenter
                        iconName: "skip-previous"
                        iconSize: 32
                        visualSize: 56
                        text: qsTr("Previous")
                        onClicked: { root.player.previous(); MobilePlatform.haptic("virtualKey") }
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
                    }
                    MIconButton {
                        anchors.verticalCenter: parent.verticalCenter
                        iconName: "skip-next"
                        iconSize: 32
                        visualSize: 56
                        text: qsTr("Next")
                        onClicked: { root.player.next(); MobilePlatform.haptic("virtualKey") }
                    }
                }
                Row {
                    anchors.horizontalCenter: parent.horizontalCenter
                    spacing: MTokens.space.s
                    MButton { objectName: "nowPlayingQueue"; variant: "tonal"; iconName: "queue"; text: qsTr("Up next"); onClicked: root.queueRequested() }
                    MButton { variant: "tonal"; iconName: "lyrics"; text: qsTr("Lyrics") }
                }
            }
        }
    }
}
