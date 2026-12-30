import QtQuick
import YtmDesktop

// Pull to refresh (14.5.4) for a Flickable or ListView (`target`): pulling down past the top
// shows a disc that fills as you pull; letting go past `threshold` emits refreshRequested() and
// keeps the spinner until the page sets `refreshing` back to false. The page shows its cached
// content meanwhile (ADR-0180). Not a gesture-only action: refresh() is the same thing, for a
// page's ⋮ → Refresh and for TalkBack (a11yActions).
Item {
    id: root
    /** The Flickable this refreshes (its boundsBehavior is set to allow the overscroll). */
    property Flickable target: null
    property bool refreshing: false
    /** Pull distance that triggers a refresh. */
    property real threshold: 80
    readonly property real pull: target ? Math.max(0, -target.verticalOvershoot) : 0
    readonly property real progress: Math.min(1, pull / threshold)
    property var a11yActions: [{ name: qsTr("Refresh"), run: () => root.refresh() }]

    signal refreshRequested()

    function refresh() {
        if (refreshing)
            return
        refreshing = true
        refreshRequested()
    }

    width: target ? target.width : 0
    height: 0
    x: target ? target.x : 0
    y: target ? target.y : 0
    z: 10

    onTargetChanged: if (target) target.boundsBehavior = Flickable.DragOverBounds
    Connections {
        target: root.target
        function onDraggingChanged() {
            if (!root.target.dragging && root.pull >= root.threshold)
                root.refresh()
        }
    }

    Rectangle {
        id: disc
        objectName: "refreshIndicator"
        readonly property real shownY: root.refreshing ? MTokens.space.l : Math.min(root.pull, root.threshold * 1.4) - height - MTokens.space.s + MTokens.space.l * root.progress
        width: 40
        height: 40
        radius: 20
        anchors.horizontalCenter: parent.horizontalCenter
        y: shownY
        visible: root.refreshing || root.pull > 0
        color: Theme.surfaceRaised
        border.width: 1
        border.color: Theme.hairline
        Accessible.role: Accessible.Indicator
        Accessible.name: root.refreshing ? qsTr("Refreshing") : qsTr("Pull to refresh")
        Behavior on y { enabled: !root.target || !root.target.dragging; NumberAnimation { duration: Theme.motion.normal; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.standard } }
        Spinner {
            anchors.centerIn: parent
            size: 22
            thickness: 2.5
            running: root.refreshing
            visible: root.refreshing
        }
        Icon {
            anchors.centerIn: parent
            visible: !root.refreshing
            name: "chevron-down"
            size: 22
            color: root.progress >= 1 ? Theme.accent : Theme.textSecondary
            rotation: root.progress * 180
            opacity: 0.4 + 0.6 * root.progress
        }
    }
}
