import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// Small delayed tooltip above its parent.
T.ToolTip {
    id: control
    delay: 500
    timeout: 4000
    y: -implicitHeight - 6
    x: (parent ? (parent.width - implicitWidth) / 2 : 0)
    padding: Theme.spacing.s
    font.family: Theme.fontFamily
    font.pixelSize: Theme.font.caption

    contentItem: Text {
        textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
        text: control.text
        font: control.font
        color: Theme.textPrimary
    }
    background: Rectangle {
        radius: Theme.radius.s
        color: Theme.surfaceRaised
        border.color: Theme.divider
    }
    enter: Transition { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.fast } }
    exit: Transition { NumberAnimation { property: "opacity"; from: 1; to: 0; duration: Theme.motion.fast } }
}
