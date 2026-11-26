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
    background: Rectangle {
        radius: Theme.radius.m
        color: Theme.surfaceRaised
        border.color: Theme.divider
    }
    enter: Transition { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.fast } }
    exit: Transition { NumberAnimation { property: "opacity"; from: 1; to: 0; duration: Theme.motion.fast } }
}
