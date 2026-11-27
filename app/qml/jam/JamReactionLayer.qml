import QtQuick
import YtmDesktop

// Floating emoji (10.7.3): each reaction burst from the room rises from the bottom edge and
// fades. Only the fixed set of 12 emoji ever arrives (schema-checked), shown as plain text.
// Bursts are capped so a busy room can't flood the scene graph.
Item {
    id: floatLayer
    property int maxFloating: 24
    clip: true

    function spawn(emoji, count) {
        const n = Math.min(count, 5)
        for (let i = 0; i < n && floaters.count < floatLayer.maxFloating; ++i)
            floaters.append({ emoji: emoji, x0: 0.15 + Math.random() * 0.7, delay: i })
    }

    Connections {
        target: Jam
        function onReaction(emoji, count) { floatLayer.spawn(emoji, count) }
    }

    ListModel { id: floaters }

    Repeater {
        model: floaters
        delegate: Text {
            id: floater
            required property int index
            required property string emoji
            required property real x0
            required property int delay
            textFormat: Text.PlainText
            text: emoji
            font.pixelSize: Theme.font.headline
            x: x0 * floatLayer.width
            y: floatLayer.height
            Accessible.ignored: true
            SequentialAnimation {
                running: true
                PauseAnimation { duration: Theme.motion.fast * 0.75 * floater.delay } // staggered by the burst index; 0 with animation off
                ParallelAnimation {
                    NumberAnimation { target: floater; property: "y"; to: floatLayer.height * 0.15; duration: Theme.motion.slow * 8; easing.type: Easing.OutQuad }
                    NumberAnimation { target: floater; property: "opacity"; from: 1; to: 0; duration: Theme.motion.slow * 8; easing.type: Easing.InQuad }
                }
                ScriptAction { script: floaters.remove(floater.index) }
            }
        }
    }
}
