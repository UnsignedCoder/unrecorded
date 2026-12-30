import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// "Up next" at the foot of Now Playing (14.6.5): the next song in a strip shaped like the top of
// a sheet (rounded top, a handle). Tap it, or drag it up, and the queue sheet opens. TalkBack
// reads "Up next: Glasshouse by Ottilie & the Fog" and a double-tap opens the queue.
T.AbstractButton {
    id: peek
    /** The next track ({title, artistsText, thumbnail, tint}); empty when nothing follows. */
    property var track: ({})
    /** How far an upward drag has gone (0 to 1, for the lift). */
    readonly property real lift: drag.active ? Math.min(1, Math.max(0, -drag.lastDy) / 120) : 0

    readonly property bool hasNext: !!track && !!track.title

    focusPolicy: Qt.StrongFocus
    implicitWidth: 320
    implicitHeight: Math.max(MTokens.rowSong, texts.implicitHeight + 2 * MTokens.space.s) + MTokens.space.m
    Accessible.role: Accessible.Button
    Accessible.name: hasNext ? qsTr("Up next: %1 by %2").arg(track.title).arg(track.artistsText || "") : qsTr("Up next: nothing queued")
    Accessible.description: qsTr("Double-tap to open the queue")
    Accessible.onPressAction: peek.clicked()

    background: Rectangle {
        topLeftRadius: MTokens.radius.xl
        topRightRadius: MTokens.radius.xl
        color: Theme.surfaceRaised
        transform: Translate { y: -peek.lift * MTokens.space.l }
        MStateLayer { topLeftRadius: MTokens.radius.xl; topRightRadius: MTokens.radius.xl; pressed: peek.pressed }
        FocusRing { anchors.fill: parent; shown: peek.visualFocus; radius: MTokens.radius.xl }
        Rectangle {
            anchors.horizontalCenter: parent.horizontalCenter
            y: MTokens.space.s - 2
            width: MTokens.handleWidth
            height: MTokens.handleHeight
            radius: height / 2
            color: Theme.textSecondary
            opacity: 0.6
        }
    }
    contentItem: Item {
        transform: Translate { y: -peek.lift * MTokens.space.l }
        MArtwork {
            id: art
            x: MTokens.space.l
            y: MTokens.space.m + (parent.height - MTokens.space.m - height) / 2
            width: 40
            height: 40
            radius: MTokens.radius.xs
            visible: peek.hasNext
            url: peek.track.thumbnail || ""
            identity: peek.track.title || ""
            tint: peek.track.tint !== undefined && peek.track.tint !== "" ? peek.track.tint : Theme.surface
        }
        Column {
            id: texts
            anchors.left: peek.hasNext ? art.right : parent.left
            anchors.leftMargin: MTokens.space.l
            anchors.right: icon.left
            anchors.rightMargin: MTokens.space.s
            y: MTokens.space.m + (parent.height - MTokens.space.m - height) / 2
            MText {
                width: parent.width
                role: "caption"
                secondary: true
                text: peek.hasNext ? qsTr("Up next") : qsTr("Up next: nothing queued")
                wrapMode: Text.Wrap
                maximumLineCount: 2
            }
            MText {
                objectName: "upNextTitle"
                width: parent.width
                visible: peek.hasNext
                role: "titleSmall"
                text: peek.hasNext ? peek.track.title + (peek.track.artistsText ? " \u00b7 " + peek.track.artistsText : "") : ""
                wrapMode: Text.Wrap
                maximumLineCount: 2
            }
        }
        Icon {
            id: icon
            anchors.right: parent.right
            anchors.rightMargin: MTokens.space.l
            y: MTokens.space.m + (parent.height - MTokens.space.m - height) / 2
            name: "queue"
            size: MTokens.icon
            color: Theme.textSecondary
        }
    }
    // Drag up to open the queue (the same as a tap).
    MVelocity { id: speed }
    DragHandler {
        id: drag
        target: null
        xAxis.enabled: false
        dragThreshold: MTokens.dragThreshold
        // The button holds the press: the drag has to be able to take it over.
        grabPermissions: PointerHandler.CanTakeOverFromAnything
        property real lastDy: 0
        // Measured from the press (the button holds the press until the drag takes over).
        onCentroidChanged: if (active) { lastDy = centroid.scenePosition.y - centroid.scenePressPosition.y; speed.sample(lastDy) }
        onActiveChanged: {
            if (active) {
                lastDy = centroid.scenePosition.y - centroid.scenePressPosition.y
                return
            }
            if (-lastDy > 48 || speed.velocity() < -MTokens.flingVelocity)
                peek.clicked()
        }
    }
}
