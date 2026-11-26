import QtQuick
import YtmDesktop

// Thin, non-blocking status strip (offline, fallback player in use). Never covers content.
Rectangle {
    id: banner
    property string iconName: "offline"
    property string text
    property color tint: Theme.surfaceRaised
    implicitHeight: visible ? 36 : 0
    color: tint
    Accessible.role: Accessible.StatusBar
    Accessible.name: text

    Row {
        anchors.centerIn: parent
        spacing: Theme.spacing.s
        Icon { name: banner.iconName; size: 18; anchors.verticalCenter: parent.verticalCenter }
        Label { text: banner.text; anchors.verticalCenter: parent.verticalCenter }
    }
}
