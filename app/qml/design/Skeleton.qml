import QtQuick
import YtmDesktop

// Loading placeholder with a soft shimmer (Theme.motion.shimmer per sweep; 0 = static, ADR-0150).
Rectangle {
    id: root
    color: Theme.surfaceRaised
    radius: Theme.radius.s
    clip: true
    Accessible.ignored: true

    Rectangle {
        id: shine
        width: parent.width * 0.6
        height: parent.height
        visible: Theme.motion.shimmer > 0
        gradient: Gradient {
            orientation: Gradient.Horizontal
            GradientStop { position: 0.0; color: "transparent" }
            GradientStop { position: 0.5; color: Theme.hover }
            GradientStop { position: 1.0; color: "transparent" }
        }
        NumberAnimation on x {
            from: -shine.width
            to: root.width
            duration: Math.max(1, Theme.motion.shimmer)
            loops: Animation.Infinite
            running: root.visible && Theme.motion.shimmer > 0
        }
    }
}
