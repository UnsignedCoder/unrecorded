import QtQuick
import YtmDesktop

// Bottom player bar (7.1): artwork, title and linked artists/album, like/dislike; shuffle,
// previous, play, next, repeat; the seek bar (buffered ranges + hover time) along the top
// edge; volume with mute, output device picker, Jam, queue, mini player and expand to Now Playing.
// Skinnable slot: a skin's PlayerBar gets the same PlayerBridge and PlayerUi.
// Unrecorded Connect (ADR-0205): while another of the user's devices plays, the bar shows that
// device's track and live position under a "Playing on <device>" strip, and its controls and
// volume act on that device.
Rectangle {
    Accessible.role: Accessible.Pane
    Accessible.name: qsTr("Player")
    id: bar
    implicitHeight: 84
    color: Theme.surface
    // Hidden under full-screen lyrics, which bring their own compact player (FullScreenLyrics).
    visible: (PlayerBridge.hasTrack || Connect.remoteActive) && !PlayerUi.lyricsImmersive

    /** Another device plays: show and control it. */
    readonly property bool remote: Connect.remoteActive
    /** What the bar shows: the local track, or the remote device's. */
    readonly property var shownTrack: remote ? ({ videoId: Connect.remoteDevice.videoId || "", title: Connect.remoteDevice.title || "", thumbnail: Connect.remoteDevice.thumbnail || "" }) : PlayerBridge.track

    /** The output device menu. */
    property alias deviceMenu: deviceMenu
    /** Opens the output device menu (button, or a shortcut later). */
    function openDeviceMenu() {
        AppSettings.refreshOutputDevices()
        deviceMenu.popup(deviceButton, 0, -deviceMenu.implicitHeight - Theme.spacing.s)
    }
    function openSleepMenu() {
        sleepMenu.popup(sleepButton, 0, -sleepMenu.implicitHeight - Theme.spacing.s)
    }
    /** The sleep timer's time left as the bar shows it ("End of song" or m:ss). */
    readonly property string sleepLabel: !PlayerBridge.sleepTimerActive ? ""
        : PlayerBridge.sleepTimerMode === "endOfTrack" ? qsTr("End of song") : PlayerUi.formatTime(PlayerBridge.sleepTimerRemaining)

    // The edge between the page and the bar (ADR-0151): a hairline, not a border.
    Rectangle { width: parent.width; height: 1; color: Theme.hairline }

    // Track change (ADR-0150): the new art fades in over the old one and the text eases in.
    property string shownVideoId: ""
    readonly property string currentVideoId: bar.shownTrack.videoId || ""
    onCurrentVideoIdChanged: {
        if (shownVideoId !== "" && currentVideoId !== "" && currentVideoId !== shownVideoId && Theme.motion.normal > 0) {
            previousArt.url = currentArt.url
            trackChange.restart()
        }
        shownVideoId = currentVideoId
    }
    ParallelAnimation {
        id: trackChange
        NumberAnimation { target: currentArt; property: "opacity"; from: 0; to: 1; duration: Theme.motion.normal; easing.type: Easing.OutCubic }
        NumberAnimation { target: trackText; property: "opacity"; from: 0; to: 1; duration: Theme.motion.normal; easing.type: Easing.OutCubic }
        NumberAnimation { target: trackText; property: "x"; from: 8; to: 0; duration: Theme.motion.normal; easing.type: Easing.OutCubic }
    }

    PlayingOnBar {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Theme.spacing.l
        anchors.rightMargin: Theme.spacing.l
        anchors.bottom: parent.top
        anchors.bottomMargin: Theme.spacing.s
        z: 3
    }

    // Volume both ways: a remote asks for a volume here, and ours goes into presence.
    Connections {
        target: Connect
        function onVolumeRequested(volume, hasMute, muted) {
            if (hasMute) {
                PlayerBridge.muted = muted
            } else {
                PlayerBridge.volume = volume
            }
        }
    }
    Component.onCompleted: Connect.reportLocalVolume(PlayerBridge.volume, PlayerBridge.muted)
    Connections {
        target: PlayerBridge
        function onVolumeChanged() { Connect.reportLocalVolume(PlayerBridge.volume, PlayerBridge.muted) }
    }

    SeekBar {
        id: seek
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.topMargin: -8
        height: 16
        z: 2
    }

    // --- Left: what's playing ---
    Row {
        id: info
        anchors.left: parent.left
        anchors.leftMargin: Theme.spacing.l
        anchors.verticalCenter: parent.verticalCenter
        width: Math.max(220, Math.min(420, bar.width * 0.3))
        spacing: Theme.spacing.m

        Item {
            width: 52
            height: 52
            anchors.verticalCenter: parent.verticalCenter
            Artwork {
                id: previousArt
                anchors.fill: parent
                visible: trackChange.running
                sizePx: 120
                radius: Theme.radius.s
                onVisibleChanged: if (!visible) url = ""
            }
            Artwork {
                id: currentArt
                anchors.fill: parent
                url: bar.shownTrack.thumbnail || ""
                sizePx: 120
                radius: Theme.radius.s
            }
            TapHandler { onTapped: PlayerUi.toggleNowPlaying() }
            HoverHandler { cursorShape: Qt.PointingHandCursor }
            Accessible.role: Accessible.Button
            Accessible.name: qsTr("Open Now Playing")
            Accessible.onPressAction: PlayerUi.toggleNowPlaying()
            // Keyboard: a Tab stop that opens Now Playing with Enter or Space (9.8).
            activeFocusOnTab: true
            Keys.onReturnPressed: PlayerUi.toggleNowPlaying()
            Keys.onEnterPressed: PlayerUi.toggleNowPlaying()
            Keys.onSpacePressed: PlayerUi.toggleNowPlaying()
            FocusRing { shown: parent.activeFocus; radius: Theme.radius.s + 2 }
        }
        Item {
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width - 52 - (likeButtons.visible ? likeButtons.width + parent.spacing : 0) - parent.spacing
            height: trackText.implicitHeight
            clip: trackChange.running
        Column {
            id: trackText
            width: parent.width
            spacing: 2
            Label {
                width: parent.width
                role: "title"
                text: bar.remote ? (Connect.remoteDevice.title || "") : PlayerBridge.ad ? qsTr("Advertisement") : (PlayerBridge.track.title || "")
            }
            ArtistLinks {
                width: parent.width
                height: implicitHeight
                track: PlayerBridge.track
                visible: !PlayerBridge.ad && !bar.remote
            }
            Label {
                width: parent.width
                visible: bar.remote
                secondary: true
                text: Connect.remoteDevice.artist || ""
            }
            Label {
                width: parent.width
                role: "caption"
                secondary: true
                visible: !bar.remote && (PlayerBridge.source === "fallback" || PlayerBridge.source === "cache")
                text: PlayerBridge.source === "fallback" ? qsTr("Via YouTube's player") : qsTr("Downloaded")
            }
        }
        }
        Row {
            id: likeButtons
            anchors.verticalCenter: parent.verticalCenter
            visible: !bar.remote
            IconButton {
                iconName: PlayerBridge.like === "dislike" ? "thumb-down-filled" : "thumb-down"
                iconSize: 20
                active: PlayerBridge.like === "dislike"
                toolTip: PlayerBridge.like === "dislike" ? qsTr("Remove dislike") : qsTr("Dislike")
                onClicked: PlayerBridge.toggleDislike()
            }
            IconButton {
                iconName: PlayerBridge.like === "like" ? "thumb-up-filled" : "thumb-up"
                iconSize: 20
                active: PlayerBridge.like === "like"
                toolTip: PlayerBridge.like === "like" ? qsTr("Remove like") : qsTr("Like")
                onClicked: PlayerBridge.toggleLike()
            }
            // Save the playing song to a playlist without going through the queue (2026-11-27).
            IconButton {
                objectName: "playerAddToPlaylist"
                iconName: "playlist-add"
                iconSize: 20
                enabled: (PlayerBridge.track.videoId || "") !== ""
                toolTip: qsTr("Add to playlist")
                onClicked: ItemMenus.addToPlaylist([PlayerBridge.track.videoId], PlayerBridge.track.title || "")
            }
        }
    }

    // --- Centre: transport + time ---
    Column {
        anchors.centerIn: parent
        spacing: 2
        TransportControls { anchors.horizontalCenter: parent.horizontalCenter }
        Label {
            anchors.horizontalCenter: parent.horizontalCenter
            role: "caption"
            secondary: true
            text: bar.remote ? PlayerUi.formatTime(Connect.remotePositionMs) + " / " + PlayerUi.formatTime(Connect.remoteDevice.durationMs || 0)
                             : PlayerUi.formatTime(PlayerBridge.position) + " / " + PlayerUi.formatTime(PlayerBridge.duration)
        }
    }

    // --- Right: volume, device, queue, mini player, expand ---
    Row {
        anchors.right: parent.right
        anchors.rightMargin: Theme.spacing.l
        anchors.verticalCenter: parent.verticalCenter
        spacing: Theme.spacing.xs

        IconButton {
            anchors.verticalCenter: parent.verticalCenter
            iconName: PlayerBridge.muted || PlayerBridge.volume === 0 ? "volume-mute" : "volume"
            toolTip: PlayerBridge.muted ? qsTr("Unmute") : qsTr("Mute")
            onClicked: PlayerBridge.toggleMute()
        }
        Slider {
            id: volume
            width: bar.width > 1100 ? 110 : 80
            anchors.verticalCenter: parent.verticalCenter
            from: 0; to: 1
            live: true
            stepSize: 0.05
            value: bar.remote ? (Connect.remoteDevice.muted ? 0 : (Connect.remoteDevice.volume || 0)) : PlayerBridge.muted ? 0 : PlayerBridge.volume
            hoverText: (v) => Math.round(v * 100) + "%"
            onMoved: bar.remote ? Connect.setRemoteVolume(value) : PlayerBridge.volume = value
            Accessible.name: qsTr("Volume")
            WheelHandler {
                onWheel: (event) => PlayerBridge.volume = Math.max(0, Math.min(1, (PlayerBridge.muted ? 0 : PlayerBridge.volume) + (event.angleDelta.y > 0 ? 0.05 : -0.05)))
            }
        }
        IconButton {
            id: deviceButton
            anchors.verticalCenter: parent.verticalCenter
            iconName: "speaker"
            active: bar.outputDevice !== ""
            toolTip: qsTr("Output: %1").arg(bar.deviceName(bar.outputDevice))
            onClicked: bar.openDeviceMenu()
        }
        // Your other devices: play there, control them, add one (Unrecorded Connect, plan 10.10.5).
        ConnectButton {
            anchors.verticalCenter: parent.verticalCenter
            width: 40; height: 40
        }
        // Start a Jam, or see the one you're in (2026-11-28).
        JamButton {
            anchors.verticalCenter: parent.verticalCenter
            width: 40; height: 40
        }
        // The sleep timer (14.8.3, ADR-0346): a moon, and the time left while it runs.
        IconButton {
            id: sleepButton
            objectName: "playerSleepTimer"
            anchors.verticalCenter: parent.verticalCenter
            visible: !bar.remote
            iconName: "sleep-timer"
            iconSize: 20
            active: PlayerBridge.sleepTimerActive
            toolTip: PlayerBridge.sleepTimerActive ? qsTr("Sleep timer: %1").arg(bar.sleepLabel) : qsTr("Sleep timer")
            onClicked: bar.openSleepMenu()
        }
        Label {
            objectName: "playerSleepRemaining"
            anchors.verticalCenter: parent.verticalCenter
            visible: !bar.remote && PlayerBridge.sleepTimerActive
            role: "caption"
            secondary: !PlayerBridge.sleepTimerFading
            text: bar.sleepLabel
        }
        IconButton {
            anchors.verticalCenter: parent.verticalCenter
            iconName: "queue"
            active: PlayerUi.queueOpen
            toolTip: qsTr("Queue")
            onClicked: PlayerUi.toggleQueue()
        }
        IconButton {
            anchors.verticalCenter: parent.verticalCenter
            iconName: "mini-player"
            active: PlayerUi.miniPlayerOpen
            toolTip: qsTr("Mini player (Ctrl+Shift+M)")
            onClicked: PlayerUi.toggleMiniPlayer()
        }
        IconButton {
            anchors.verticalCenter: parent.verticalCenter
            iconName: PlayerUi.nowPlayingOpen ? "chevron-down" : "chevron-up"
            toolTip: PlayerUi.nowPlayingOpen ? qsTr("Close Now Playing") : qsTr("Open Now Playing")
            onClicked: PlayerUi.toggleNowPlaying()
        }
    }

    // Output devices, shared with Settings (AppSettings "playback.output_device", applied live).
    // The first row is "System default", which follows Windows (headphones plugged in, etc.).
    readonly property string outputDevice: AppSettings.revision >= 0 ? (AppSettings.value("playback.output_device") || "") : ""
    function deviceName(id) {
        const rows = AppSettings.outputDevices
        for (let i = 0; i < rows.length; ++i)
            if (rows[i].id === id) return rows[i].name
        return id === "" ? qsTr("System default") : qsTr("Saved device")
    }
    ContextMenu {
        id: sleepMenu
        objectName: "sleepMenu"
        width: 240
        MenuItem { objectName: "sleepMenu_5"; text: qsTr("5 minutes"); onTriggered: PlayerBridge.startSleepTimer(5) }
        MenuItem { objectName: "sleepMenu_10"; text: qsTr("10 minutes"); onTriggered: PlayerBridge.startSleepTimer(10) }
        MenuItem { objectName: "sleepMenu_15"; text: qsTr("15 minutes"); onTriggered: PlayerBridge.startSleepTimer(15) }
        MenuItem { objectName: "sleepMenu_30"; text: qsTr("30 minutes"); onTriggered: PlayerBridge.startSleepTimer(30) }
        MenuItem { objectName: "sleepMenu_45"; text: qsTr("45 minutes"); onTriggered: PlayerBridge.startSleepTimer(45) }
        MenuItem { objectName: "sleepMenu_60"; text: qsTr("1 hour"); onTriggered: PlayerBridge.startSleepTimer(60) }
        MenuItem { objectName: "sleepMenu_90"; text: qsTr("1 h 30 min"); onTriggered: PlayerBridge.startSleepTimer(90) }
        MenuItem { objectName: "sleepMenu_120"; text: qsTr("2 hours"); onTriggered: PlayerBridge.startSleepTimer(120) }
        MenuSeparator {}
        MenuItem {
            objectName: "sleepMenu_endOfTrack"
            text: qsTr("End of song")
            onTriggered: PlayerBridge.sleepAtEndOfTrack()
        }
        MenuItem {
            objectName: "sleepMenu_off"
            text: qsTr("Turn off timer")
            iconName: "close"
            shown: PlayerBridge.sleepTimerActive
            onTriggered: PlayerBridge.cancelSleepTimer()
        }
    }
    ContextMenu {
        id: deviceMenu
        width: 340
        Instantiator {
            model: AppSettings.outputDevices
            delegate: MenuItem {
                required property var modelData
                text: modelData.id === "" ? qsTr("System default (follows Windows)") : modelData.name
                iconName: bar.outputDevice === modelData.id ? "check" : ""
                reserveIcon: true
                onTriggered: {
                    const why = AppSettings.setValue("playback.output_device", modelData.id)
                    if (why !== "") PlayerBridge.toast(why)
                }
            }
            onObjectAdded: (index, object) => deviceMenu.insertItem(index, object)
            onObjectRemoved: (index, object) => deviceMenu.removeItem(object)
        }
    }
}
