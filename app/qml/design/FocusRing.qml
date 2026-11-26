import QtQuick
import YtmDesktop

// Keyboard focus indicator (plan 9.8): drawn only for keyboard focus (visualFocus), never on click.
Rectangle {
    anchors.fill: parent
    anchors.margins: -3
    color: "transparent"
    border.width: 2
    border.color: Theme.focus
    radius: 8
    Accessible.ignored: true
}
