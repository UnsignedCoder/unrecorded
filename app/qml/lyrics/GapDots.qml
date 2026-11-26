pragma ComponentBehavior: Bound
import QtQuick
import YtmDesktop

// Instrumental-gap indicator (8.3.4): three dots that fill one after another with `progress`
// (LyricsModel.gapProgress). Only built while a gap is on screen (a Loader in the line).
Row {
    id: root
    property real progress: 0
    property real dotSize: 12
    property color color: Theme.textPrimary
    spacing: dotSize * 0.6
    Accessible.role: Accessible.ProgressBar
    Accessible.name: qsTr("Instrumental")

    Repeater {
        model: 3
        Rectangle {
            required property int index
            readonly property real fill: Math.max(0, Math.min(1, root.progress * 3 - index))
            width: root.dotSize
            height: root.dotSize
            radius: width / 2
            color: root.color
            opacity: 0.25 + 0.75 * fill
            scale: 0.75 + 0.25 * fill
        }
    }
}
