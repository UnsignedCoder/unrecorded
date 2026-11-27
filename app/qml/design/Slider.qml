import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// Horizontal slider for seek and volume. `bufferedRanges` ([[from, to], ...] in value units)
// draws what's already downloaded behind the played part (plan 6.4.2). The handle shows on
// hover/drag only; `hoverText(value)` labels the hover position (e.g. "1:23").
T.Slider {
    id: control
    property var bufferedRanges: []
    property var hoverText: null
    readonly property real hoverValue: from + (to - from) * Math.max(0, Math.min(1, hover.point.position.x / Math.max(1, availableWidth)))

    /**
     * The value under the handle while dragging (snapped to stepSize), else `value`. `live` is
     * off, so `value` only changes on release; labels next to the slider bind to this instead
     * so they follow the drag (UI polish 2026-11-27).
     */
    readonly property real liveValue: {
        if (!pressed)
            return value
        const raw = valueAt(position)
        return stepSize > 0 ? Math.min(to, Math.max(from, from + Math.round((raw - from) / stepSize) * stepSize)) : raw
    }

    implicitWidth: 200
    implicitHeight: 20
    focusPolicy: Qt.StrongFocus
    live: false // seek on release, not while dragging (no request storm)
    Accessible.role: Accessible.Slider
    /** Accessible name when the visible label sits outside the control (a settings row's title), 9.8. */
    property string accessibleName: ""
    Accessible.name: accessibleName

    HoverHandler { id: hover }

    // What's drawn (ADR-0150): follows the value with a short glide, so a seek or a click on
    // the track moves the fill smoothly; while dragging it tracks the pointer exactly.
    property real shownPosition: visualPosition
    Behavior on shownPosition {
        enabled: !control.pressed
        NumberAnimation { duration: Theme.motion.fast; easing.type: Easing.OutCubic }
    }

    background: Item {
        x: control.leftPadding
        y: control.topPadding + control.availableHeight / 2 - height / 2
        width: control.availableWidth
        height: control.hovered || control.pressed ? 6 : 4
        Behavior on height { NumberAnimation { duration: Theme.motion.fast } }

        Rectangle { anchors.fill: parent; radius: height / 2; color: Theme.divider }
        Repeater {
            model: control.bufferedRanges
            delegate: Rectangle {
                required property var modelData
                readonly property real span: Math.max(1e-9, control.to - control.from)
                x: parent.width * Math.max(0, (modelData[0] - control.from) / span)
                width: parent.width * Math.max(0, Math.min(modelData[1], control.to) - Math.max(modelData[0], control.from)) / span
                height: parent.height
                radius: height / 2
                color: Theme.textDisabled
            }
        }
        Rectangle {
            width: control.shownPosition * parent.width
            height: parent.height
            radius: height / 2
            color: Theme.accent
        }
    }

    handle: Rectangle {
        x: control.leftPadding + control.shownPosition * (control.availableWidth - width)
        y: control.topPadding + control.availableHeight / 2 - height / 2
        width: 14
        height: 14
        radius: 7
        color: Theme.textPrimary
        // Grows in on hover instead of popping (and grows a little more while dragged).
        scale: control.pressed ? 1.15 : control.hovered || control.visualFocus ? 1 : 0
        visible: scale > 0
        Behavior on scale { NumberAnimation { duration: Theme.motion.fast; easing.type: Easing.OutCubic } }
        FocusRing { shown: control.activeFocus; radius: 10 }
    }

    ToolTip {
        visible: control.hoverText !== null && (hover.hovered || control.pressed)
        text: control.hoverText ? control.hoverText(control.pressed ? control.valueAt(control.visualPosition) : control.hoverValue) : ""
        x: Math.max(0, Math.min(control.width - implicitWidth, (control.pressed ? control.visualPosition * control.width : hover.point.position.x) - implicitWidth / 2))
        delay: 0
    }
}
