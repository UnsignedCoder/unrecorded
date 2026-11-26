import QtQuick
import YtmDesktop

// Loading placeholder with a soft shimmer. Honours "reduce motion" via Theme.motion (0 = static).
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
        visible: Theme.motion.slow > 0
        gradient: Gradient {
            orientation: Gradient.Horizontal
            GradientStop { position: 0.0; color: "transparent" }
            GradientStop { position: 0.5; color: Theme.hover }
            GradientStop { position: 1.0; color: "transparent" }
        }
        NumberAnimation on x {
            from: -shine.width
            to: root.width
            duration: Math.max(1, Theme.motion.slow * 4)
            loops: Animation.Infinite
            running: root.visible && Theme.motion.slow > 0
        }
    }
}
