import QtQuick
import YtmDesktop

// One row of the queue sheet (14.6.5, MOBILE_UX.md "Queue (bottom sheet)"): 40 dp artwork, title
// and artist, and a 48 dp drag handle on the right. Tap plays it; the playing row is marked and
// can't be removed. The sheet does the swipe (MSwipeRow) and the drag (DragReorder); this row only
// reports. The whole row is one accessible node ("Glasshouse, Ottilie & the Fog, 2:58") with the
// gesture twins in `a11yActions`: Play, Move up, Move down, Play next, Remove (ADR-0283).
FocusScope {
    id: row
    property int index: -1
    property int count: 0
    property bool current: false
    property string title: ""
    property string artistsText: ""
    property string durationLabel: ""
    property string thumbnail: ""
    property color tint: Theme.surfaceRaised
    /** Title lines before it wraps no further (two once the font scale grows). */
    property int titleLines: 1
    /** The drag handle, for the sheet's drag (it maps the finger through it). */
    readonly property alias handle: handle

    signal playRequested()
    signal moveRequested(int delta)
    signal playNextRequested()
    signal removeRequested()
    signal menuRequested(Item anchor)
    /** The handle was pressed (y in the handle's coordinates) / moved / let go. */
    signal dragStarted(real y)
    signal dragMoved(real y)
    signal dragEnded()
    signal dragCancelled()

    readonly property var a11yActions: {
        const actions = [{ name: qsTr("Play"), run: () => row.playRequested() }]
        if (index > 0)
            actions.push({ name: qsTr("Move up"), run: () => row.moveRequested(-1) })
        if (index < count - 1)
            actions.push({ name: qsTr("Move down"), run: () => row.moveRequested(1) })
        if (!current)
            actions.push({ name: qsTr("Play next"), run: () => row.playNextRequested() })
        if (!current)
            actions.push({ name: qsTr("Remove from queue"), run: () => row.removeRequested() })
        return actions
    }

    activeFocusOnTab: true
    Accessible.role: Accessible.Button
    Accessible.name: (current ? qsTr("Now playing") + ", " : "") + title
                     + (artistsText !== "" ? ", " + artistsText : "") + (durationLabel !== "" ? ", " + durationLabel : "")
    Accessible.description: current ? "" : qsTr("Double-tap to play. Actions: move up, move down, play next, remove.")
    Accessible.onPressAction: row.playRequested()
    Keys.onReturnPressed: row.playRequested()
    Keys.onEnterPressed: row.playRequested()
    Keys.onDeletePressed: if (!row.current) row.removeRequested()
    Keys.onUpPressed: event => { if (event.modifiers & Qt.ControlModifier) row.moveRequested(-1); else event.accepted = false }
    Keys.onDownPressed: event => { if (event.modifiers & Qt.ControlModifier) row.moveRequested(1); else event.accepted = false }

    Rectangle {
        anchors.fill: parent
        color: row.current ? Qt.alpha(Theme.accent, 0.14) : Theme.surfaceRaised
    }
    MStateLayer { pressed: tap.pressed }
    FocusRing { anchors.fill: parent; anchors.margins: 2; shown: row.activeFocus }

    MArtwork {
        id: art
        x: MTokens.space.l
        anchors.verticalCenter: parent.verticalCenter
        width: 40
        height: 40
        radius: MTokens.radius.xs
        url: row.thumbnail
        identity: row.title
        tint: row.tint
        // The playing row: a play glyph over its art.
        Rectangle {
            anchors.fill: parent
            visible: row.current
            radius: parent.radius
            color: Qt.rgba(0, 0, 0, 0.45)
            Icon { anchors.centerIn: parent; name: "play"; size: 20; color: "white" }
        }
    }
    Column {
        anchors.left: art.right
        anchors.leftMargin: MTokens.space.l
        anchors.right: handle.left
        anchors.verticalCenter: parent.verticalCenter
        MText {
            objectName: "queueRowTitle"
            width: parent.width
            role: "titleSmall"
            color: row.current ? Theme.accent : Theme.textPrimary
            text: row.title
            wrapMode: Text.Wrap
            maximumLineCount: row.titleLines
        }
        MText {
            width: parent.width
            role: "body"
            secondary: true
            text: row.artistsText + (row.durationLabel !== "" ? " \u00b7 " + row.durationLabel : "")
            wrapMode: Text.Wrap
            maximumLineCount: 1
        }
    }
    TapHandler {
        id: tap
        onTapped: row.playRequested()
        onLongPressed: {
            MobilePlatform.haptic("longPress")
            row.menuRequested(row)
        }
    }
    // The drag handle: press and drag to reorder (no long-press wait: the handle says what it does).
    Item {
        id: handle
        objectName: "queueRowHandle"
        anchors.right: parent.right
        anchors.rightMargin: MTokens.space.xs
        anchors.verticalCenter: parent.verticalCenter
        width: MTokens.touchTarget
        height: MTokens.touchTarget
        Accessible.ignored: true // TalkBack moves rows with the Move up / Move down actions
        Icon {
            anchors.centerIn: parent
            name: "drag"
            size: MTokens.icon
            color: dragArea.pressed ? Theme.textPrimary : Theme.textSecondary
        }
        MouseArea {
            id: dragArea
            anchors.fill: parent
            preventStealing: true // the list doesn't scroll and the row doesn't swipe under it
            onPressed: mouse => row.dragStarted(mouse.y)
            onPositionChanged: mouse => { if (pressed) row.dragMoved(mouse.y) }
            onReleased: row.dragEnded()
            onCanceled: row.dragCancelled()
        }
    }
}
