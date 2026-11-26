import QtQuick
import YtmDesktop

// Bottom player bar slot (6.5.3, filled out in 7.1): artwork, title/artists, transport,
// seek bar with time, volume.
Rectangle {
    id: bar
    implicitHeight: 80
    color: Theme.surface
    visible: PlayerBridge.hasTrack

    function formatTime(ms) {
        const s = Math.max(0, Math.floor(ms / 1000))
        return Math.floor(s / 60) + ":" + String(s % 60).padStart(2, "0")
    }

    Slider {
        id: seek
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.topMargin: -8
        height: 16
        from: 0
        to: Math.max(1, PlayerBridge.duration)
        value: pressed ? value : PlayerBridge.position
        enabled: PlayerBridge.duration > 0 && !PlayerBridge.ad
        hoverText: (v) => bar.formatTime(v)
        onMoved: PlayerBridge.seek(value)
        Accessible.name: qsTr("Seek")
    }

    Row {
        anchors.left: parent.left
        anchors.leftMargin: Theme.spacing.l
        anchors.verticalCenter: parent.verticalCenter
        spacing: Theme.spacing.m
        IconButton { iconName: "skip-previous"; toolTip: qsTr("Previous"); onClicked: PlayerBridge.previous(); anchors.verticalCenter: parent.verticalCenter }
        IconButton {
            iconName: PlayerBridge.playing ? "pause" : "play"
            variant: "filled"
            width: 48
            height: 48
            iconSize: 26
            toolTip: PlayerBridge.playing ? qsTr("Pause (Space)") : qsTr("Play (Space)")
            onClicked: PlayerBridge.togglePause()
        }
        IconButton { iconName: "skip-next"; toolTip: qsTr("Next"); onClicked: PlayerBridge.next(); anchors.verticalCenter: parent.verticalCenter }
        Label {
            anchors.verticalCenter: parent.verticalCenter
            role: "caption"
            secondary: true
            text: bar.formatTime(PlayerBridge.position) + " / " + bar.formatTime(PlayerBridge.duration)
        }
    }

    Row {
        anchors.centerIn: parent
        spacing: Theme.spacing.m
        width: Math.min(560, bar.width - 760)
        Artwork {
            width: 48
            height: 48
            url: PlayerBridge.track.thumbnail || ""
            sizePx: 120
            radius: Theme.radius.s
        }
        Column {
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width - 60
            Label { width: parent.width; role: "title"; text: PlayerBridge.ad ? qsTr("Advertisement") : (PlayerBridge.track.title || "") }
            Label {
                width: parent.width
                role: "caption"
                secondary: true
                text: (PlayerBridge.track.artistsText || "") + (PlayerBridge.source === "fallback" ? qsTr("  ·  via YouTube's player") : PlayerBridge.source === "cache" ? qsTr("  ·  downloaded") : "")
            }
        }
    }

    Row {
        anchors.right: parent.right
        anchors.rightMargin: Theme.spacing.l
        anchors.verticalCenter: parent.verticalCenter
        spacing: Theme.spacing.s
        IconButton {
            iconName: PlayerBridge.volume === 0 ? "volume-mute" : "volume"
            toolTip: qsTr("Mute")
            anchors.verticalCenter: parent.verticalCenter
            property real before: 1
            onClicked: { if (PlayerBridge.volume > 0) { before = PlayerBridge.volume; PlayerBridge.volume = 0 } else PlayerBridge.volume = before }
        }
        Slider {
            width: 120
            anchors.verticalCenter: parent.verticalCenter
            from: 0; to: 1
            live: true
            value: PlayerBridge.volume
            onMoved: PlayerBridge.volume = value
            Accessible.name: qsTr("Volume")
        }
    }
}
