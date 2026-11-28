import QtQuick
import YtmDesktop

// "Playing on <device>" (plan 10.10.5, ADR-0205): a slim accent strip on top of the player bar
// while another of your devices plays. The bar under it then shows and controls that device;
// "Play here" moves the music to this computer without a gap.
Rectangle {
    id: root
    objectName: "playingOnBar"
    visible: Connect.remoteActive
    height: visible ? 30 : 0
    color: Theme.accent
    radius: Theme.radius.s
    Accessible.role: Accessible.StatusBar
    Accessible.name: label.text

    Row {
        anchors.left: parent.left
        anchors.leftMargin: Theme.spacing.m
        anchors.verticalCenter: parent.verticalCenter
        spacing: Theme.spacing.s
        Icon {
            anchors.verticalCenter: parent.verticalCenter
            name: (Connect.remoteDevice.type === "phone" || Connect.remoteDevice.type === "tablet") ? "phone" : "computer"
            size: 16
            color: Theme.accentText
        }
        Label {
            id: label
            anchors.verticalCenter: parent.verticalCenter
            role: "caption"
            color: Theme.accentText
            text: qsTr("Playing on %1").arg(Connect.remoteDevice.name || "")
        }
    }
    Text {
        id: playHere
        objectName: "playingOnPlayHere"
        anchors.right: parent.right
        anchors.rightMargin: Theme.spacing.m
        anchors.verticalCenter: parent.verticalCenter
        textFormat: Text.PlainText
        text: qsTr("Play here")
        color: Theme.accentText
        font.family: Theme.fontFamily
        font.pixelSize: Theme.font.caption
        font.weight: Font.DemiBold
        font.underline: hover.hovered
        Accessible.role: Accessible.Button
        Accessible.name: text
        Accessible.onPressAction: Connect.playHere()
        HoverHandler { id: hover; cursorShape: Qt.PointingHandCursor }
        TapHandler { onTapped: Connect.playHere() }
    }
}
