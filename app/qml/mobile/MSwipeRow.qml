import QtQuick
import YtmDesktop

// Swipe left to remove (14.5.4): wraps a row (the default child). The row follows the finger
// over a danger-coloured "Remove" backdrop; past 40 % of the width, or a fling, it slides out and
// removeRequested() fires (the owner removes the item and offers Undo in a snackbar). Short of
// that it springs back. A drag starting within 24 dp of a side edge is left to the system's back
// gesture. remove() does the same without a gesture (TalkBack, the row's context sheet).
Item {
    id: root
    default property alias content: holder.data
    property string removeText: qsTr("Remove")
    property bool swipeEnabled: true
    property var a11yActions: [{ name: root.removeText, run: () => root.remove() }]
    readonly property real offset: holder.x

    signal removeRequested()

    function remove() {
        drag.enabled = false
        out.to = -width
        out.start()
    }
    /** Puts the row back (the owner kept the item, e.g. the removal failed). */
    function reset() {
        out.stop()
        instant = true
        holder.x = 0
        instant = false
        drag.enabled = swipeEnabled
    }
    property bool instant: false

    implicitWidth: holder.childrenRect.width
    implicitHeight: holder.childrenRect.height
    clip: true

    Rectangle {
        anchors.fill: parent
        color: Theme.danger
        visible: holder.x < 0
        Accessible.ignored: true
        Row {
            anchors.right: parent.right
            anchors.rightMargin: MTokens.space.xl
            anchors.verticalCenter: parent.verticalCenter
            spacing: MTokens.space.s
            MText { role: "label"; text: root.removeText; color: Theme.background; anchors.verticalCenter: parent.verticalCenter }
            Icon { name: "remove"; size: MTokens.icon; color: Theme.background; anchors.verticalCenter: parent.verticalCenter }
        }
    }
    Item {
        id: holder
        width: root.width
        height: root.height
        // The backdrop shows only through the gap the swipe opens.
        Rectangle { anchors.fill: parent; color: Theme.background; z: -1 }
        Behavior on x { id: springBack; enabled: !drag.active && !out.running && !root.instant; NumberAnimation { duration: Theme.motion.fast; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.standard } }
    }
    DragHandler {
        id: drag
        target: null
        enabled: root.swipeEnabled
        xAxis.enabled: true
        yAxis.enabled: false
        dragThreshold: MTokens.dragThreshold
        property bool fromEdge: false
        onActiveChanged: {
            if (active) {
                const p = root.mapToItem(null, centroid.pressPosition.x, 0)
                const w = root.Window.window ? root.Window.window.width : 1e6
                fromEdge = p.x < MTokens.edgeExclusion || p.x > w - MTokens.edgeExclusion
                return
            }
            if (fromEdge)
                return
            if (holder.x < -root.width * 0.4 || swipeSpeed.velocity() < -MTokens.flingVelocity) {
                MobilePlatform.haptic("gestureEnd")
                root.remove()
            } else {
                holder.x = 0
            }
        }
        onTranslationChanged: if (active && !fromEdge) { holder.x = Math.min(0, translation.x); swipeSpeed.sample(translation.x) }
    }
    MVelocity { id: swipeSpeed }
    NumberAnimation {
        id: out
        target: holder
        property: "x"
        duration: Theme.motion.normal
        easing.type: Easing.BezierSpline
        easing.bezierCurve: MTokens.emphasizedAccelerate
        onFinished: root.removeRequested()
    }
}
