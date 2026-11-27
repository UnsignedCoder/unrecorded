import QtQuick
import YtmDesktop

// Indeterminate progress ring: a half ring turning over a faint full ring. No Canvas or Shapes
// (cheap to draw, nothing to rasterise per frame). Static when "reduce motion" is on
// (Theme.motion 0). Used where an action is accepted but the network hasn't answered yet,
// e.g. around the play button while a track loads (ADR-0039).
Item {
    id: root
    property real size: 24
    property real thickness: 2
    property color color: Theme.accent
    property bool running: visible
    implicitWidth: size
    implicitHeight: size
    Accessible.role: Accessible.Indicator
    Accessible.name: qsTr("Loading")

    Rectangle {
        anchors.fill: parent
        radius: width / 2
        color: "transparent"
        border.width: root.thickness
        border.color: Qt.rgba(root.color.r, root.color.g, root.color.b, 0.25)
    }
    Item {
        id: arc
        anchors.fill: parent
        // The left half of a full ring, clipped: rotating it reads as a moving arc.
        Item {
            width: parent.width / 2
            height: parent.height
            clip: true
            Rectangle {
                width: arc.width
                height: arc.height
                radius: width / 2
                color: "transparent"
                border.width: root.thickness
                border.color: root.color
            }
        }
        RotationAnimator on rotation {
            from: 0
            to: 360
            duration: Math.max(1, Theme.motion.spinner)
            loops: Animation.Infinite
            running: root.running && Theme.motion.spinner > 0
        }
    }
}
