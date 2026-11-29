import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// Popup menu. Fill with MenuItem { text; iconName; onTriggered } and MenuSeparator.
T.Menu {
    id: control
    implicitWidth: 240
    implicitHeight: contentItem.implicitHeight + topPadding + bottomPadding
    padding: Theme.spacing.xs
    margins: Theme.spacing.s
    modal: false
    focus: true

    delegate: MenuItem {}
    contentItem: ListView {
        implicitHeight: contentHeight
        model: control.contentModel
        interactive: Window.window ? contentHeight > Window.window.height : false
        clip: true
        currentIndex: control.currentIndex
    }
    // Layered material (ADR-0151): the dark acrylic tint (as tooltips, 2026-11-27: the lighter
    // raised grey read as a flat box over the player bar), hairline edge, soft shadow. Solid
    // (ADR-0232): the tint sits on an opaque base, so the page never shows through the items.
    background: Surface { radius: Theme.radius.l; elevated: true; solid: true; tint: Theme.tooltip }
    // Opens quickly from 96 % (transform origin: where it was opened), closes with a plain fade.
    transformOrigin: T.Popup.TopLeft
    enter: Transition {
        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.fast; easing.type: Easing.OutCubic }
        NumberAnimation { property: "scale"; from: 0.96; to: 1; duration: Theme.motion.normal; easing.type: Easing.OutCubic }
    }
    exit: Transition { NumberAnimation { property: "opacity"; from: 1; to: 0; duration: Theme.motion.fast } }
}
