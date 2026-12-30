import QtQuick
import YtmDesktop

// The phone seek bar (14.6.5, MOBILE_UX.md "Now Playing"): a 4 dp track in a 48 dp touch area
// that grows to 8 dp with a thumb while the finger is on it, the elapsed time on the left and the
// time left on the right. A drag shows the time under the finger in a bubble above it and ticks a
// haptic every 10 s of travel; it seeks once, on release (one command, not a storm). TalkBack sees
// a slider: swipe up / down (increase / decrease) moves 10 s, and the value is read as
// "1:12 of 3:45". Arrow keys move 5 s, Page Up / Down 30 s.
FocusScope {
    id: root
    /** Playhead and length, ms. */
    property real position: 0
    property real duration  // ms (0: unknown)
    property bool seekable: duration > 0
    /** True while the finger is on the bar. */
    readonly property bool dragging: press.pressed
    /** Where the drag is (ms); the bar shows it instead of the playhead while dragging. */
    property real dragValue: 0
    readonly property real shown: dragging ? dragValue : Math.max(0, Math.min(duration, position))
    readonly property real fraction: duration > 0 ? shown / duration : 0
    /** How far one TalkBack swipe or keyboard arrow moves (ms). */
    readonly property int accessibleStep: 10000
    // The value interface Qt's accessibility bridge reads for a Slider.
    readonly property real value: shown
    readonly property real minimumValue: 0
    readonly property real maximumValue: duration
    readonly property real stepSize: accessibleStep

    signal seekRequested(real ms)

    function format(ms) { return PlayerUi.formatTime(ms) }
    /** A seek by `deltaMs` from the playhead (TalkBack, keys). */
    function step(deltaMs) {
        if (!seekable)
            return
        seekRequested(Math.max(0, Math.min(duration, position + deltaMs)))
    }

    implicitWidth: 320
    implicitHeight: MTokens.touchTarget + times.implicitHeight
    activeFocusOnTab: true
    enabled: seekable
    Accessible.role: Accessible.Slider
    Accessible.name: qsTr("Seek")
    Accessible.description: qsTr("%1 of %2").arg(format(shown)).arg(format(duration))
    Accessible.focusable: true
    Accessible.onIncreaseAction: root.step(root.accessibleStep)
    Accessible.onDecreaseAction: root.step(-root.accessibleStep)
    Keys.onRightPressed: root.step(5000)
    Keys.onLeftPressed: root.step(-5000)
    Keys.onUpPressed: root.step(5000)
    Keys.onDownPressed: root.step(-5000)
    Keys.onPressed: event => {
        if (event.key === Qt.Key_PageUp) { root.step(30000); event.accepted = true }
        else if (event.key === Qt.Key_PageDown) { root.step(-30000); event.accepted = true }
    }

    Item {
        id: touch
        objectName: "seekTouchArea"
        width: parent.width
        height: MTokens.touchTarget
        // The track: 4 dp, 8 dp while dragging.
        Rectangle {
            id: track
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width
            height: root.dragging ? 8 : 4
            radius: height / 2
            color: Qt.alpha(Theme.textPrimary, 0.2)
            Behavior on height { NumberAnimation { duration: Theme.motion.fast } }
            Rectangle {
                objectName: "seekPlayed"
                width: parent.width * root.fraction
                height: parent.height
                radius: parent.radius
                color: root.enabled ? Theme.textPrimary : Theme.textDisabled
            }
        }
        Rectangle {
            id: thumb
            objectName: "seekThumb"
            x: track.width * root.fraction - width / 2
            anchors.verticalCenter: parent.verticalCenter
            width: root.dragging ? 20 : 12
            height: width
            radius: width / 2
            color: Theme.textPrimary
            visible: root.enabled
            Behavior on width { NumberAnimation { duration: Theme.motion.fast } }
        }
        FocusRing { anchors.fill: parent; shown: root.activeFocus; radius: MTokens.radius.s }
        MouseArea {
            id: press
            anchors.fill: parent
            // The finger owns the drag: Now Playing's swipe-down never starts on the bar.
            preventStealing: true
            property int lastTick: 0
            function valueAt(x) { return Math.max(0, Math.min(root.duration, x / Math.max(1, width) * root.duration)) }
            onPressed: mouse => {
                root.dragValue = valueAt(mouse.x)
                lastTick = Math.floor(root.dragValue / 10000)
                root.forceActiveFocus(Qt.MouseFocusReason)
            }
            onPositionChanged: mouse => {
                if (!pressed)
                    return
                root.dragValue = valueAt(mouse.x)
                const tick = Math.floor(root.dragValue / 10000)
                if (tick !== lastTick) {
                    lastTick = tick
                    MobilePlatform.haptic("segmentTick")
                }
            }
            onReleased: root.seekRequested(root.dragValue)
        }
    }
    // The time under the finger, above it, while dragging.
    Rectangle {
        id: bubble
        objectName: "seekBubble"
        visible: root.dragging
        y: -height - MTokens.space.xs
        x: Math.max(0, Math.min(root.width - width, thumb.x + thumb.width / 2 - width / 2))
        width: bubbleText.implicitWidth + 2 * MTokens.space.m
        height: bubbleText.implicitHeight + 2 * MTokens.space.xs
        radius: height / 2
        color: Theme.textPrimary
        Accessible.ignored: true
        MText {
            id: bubbleText
            anchors.centerIn: parent
            role: "label"
            color: Theme.background
            text: root.format(root.dragValue)
        }
    }
    Item {
        id: times
        anchors.top: touch.bottom
        anchors.topMargin: -MTokens.space.s
        width: parent.width
        implicitHeight: elapsed.implicitHeight
        height: implicitHeight
        MText {
            id: elapsed
            objectName: "seekElapsed"
            role: "caption"
            secondary: true
            font.features: { "tnum": 1 }
            text: root.format(root.shown)
        }
        MText {
            objectName: "seekRemaining"
            anchors.right: parent.right
            role: "caption"
            secondary: true
            font.features: { "tnum": 1 }
            // Time left, as a negative count; an unknown length shows nothing.
            text: root.duration > 0 ? "\u2212" + root.format(root.duration - root.shown) : ""
        }
    }
}
