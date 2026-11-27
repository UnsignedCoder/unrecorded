pragma ComponentBehavior: Bound
import QtQuick
import YtmDesktop

// Animated album-palette background (8.4.1) and the "mesh still" share card (8.5.2): a soft
// four-colour mesh gradient drawn by one fragment shader. The only per-frame work while it
// moves is the `time` uniform, stepped by a NumberAnimation (C++ animation, no JS per frame).
// A full loop takes `loopMs` (Theme.motion.ambient); with animation off (0) it stands still.
Item {
    id: root
    property color color0: Theme.surface
    property color color1: Theme.surfaceRaised
    property color color2: Theme.background
    property color color3: Theme.overlay
    /** 0..1: how much the colours are darkened toward black (text contrast). */
    property real shade: 0.35
    /** Moves while true (and visible, and motion is on). */
    property bool animated: true
    /** The phase shown when still (0..2π). */
    property real stillTime: 1.7
    /** One full drift loop. */
    property int loopMs: Theme.motion.ambient

    ShaderEffect {
        id: fx
        anchors.fill: parent
        property real time: root.stillTime
        property real aspect: width / Math.max(1, height)
        property real shade: root.shade
        property color color0: root.color0
        property color color1: root.color1
        property color color2: root.color2
        property color color3: root.color3
        fragmentShader: "qrc:/qt/qml/YtmDesktop/shaders/meshgradient.frag.qsb"

        NumberAnimation on time {
            running: root.animated && root.visible && root.loopMs > 0
            from: root.stillTime
            to: root.stillTime + 6.2831853
            duration: Math.max(1, root.loopMs)
            loops: Animation.Infinite
        }
    }
}
