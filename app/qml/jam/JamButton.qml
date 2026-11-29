pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// Start a Jam from the player (2026-11-28): an icon button in the player bar and in the
// full-screen player. It lights up while you're in a Jam. Clicking it opens a small acrylic
// panel above it:
// - not in a Jam: name the room, optionally begin with the song that's playing, Start;
// - in a Jam: the room, how many people are in it, Copy link, Open Jam, Leave.
// Everything else (chat, kicking, the room's queue) stays on the Jam page, which the panel opens.
//
// "Begin with this song" adds the playing song once the room is live and we're its host. The
// Jam player loads it from the start, so everyone hears it from the top.
Item {
    id: root
    /** Button size (the full-screen player uses a smaller glyph). */
    property real iconSize: 22
    /** The panel (tests). */
    readonly property alias panel: panel
    /** The button (tests). */
    readonly property alias button: button

    /** A server is set (the built-in ones, or a custom address that isn't empty). */
    readonly property bool hasServer: AppSettings.revision >= 0 && (AppSettings.jamServerChoice() !== "custom" || (AppSettings.value("jam.server_url") || "") !== "")
    /** The song playing now, if any. */
    readonly property var playing: PlayerBridge.track
    readonly property bool hasSong: (playing.videoId || "") !== ""
    /** Waiting for the new room to go live to add the playing song. */
    property bool seedPending: false
    /** The song to add once live (captured at Start, so a song change in between doesn't swap it). */
    property var seedTrack: null

    implicitWidth: button.implicitWidth
    implicitHeight: button.implicitHeight

    /** Starts a room from the panel. */
    function startJam() {
        seedTrack = seedToggle.checked && hasSong ? playing : null
        seedPending = seedTrack !== null
        Jam.start(roomName.text.trim())
    }
    /** Leaves the player surfaces and shows the Jam page. */
    function openJamPage() {
        panel.close()
        PlayerUi.lyricsFullScreen = false
        PlayerUi.nowPlayingOpen = false
        PlayerUi.queueOpen = false
        if (PlayerUi.router)
            PlayerUi.router.go("jam", {})
    }

    Connections {
        target: Jam
        function onChanged() {
            if (!root.seedPending)
                return
            if (Jam.connection === "connected" && Jam.active && Jam.isHost) {
                root.seedPending = false
                if (root.seedTrack)
                    Jam.addTracks([root.seedTrack])
                root.seedTrack = null
            } else if (Jam.connection === "ended" || Jam.connection === "idle") {
                root.seedPending = false // the start failed; the bridge already said why
                root.seedTrack = null
            }
        }
    }

    IconButton {
        id: button
        objectName: "playerJam"
        anchors.fill: parent
        iconName: "jam"
        iconSize: root.iconSize
        active: Jam.active
        toolTip: Jam.active ? (Jam.roomName !== "" ? qsTr("Jam: %1").arg(Jam.roomName) : qsTr("In a Jam")) : qsTr("Start a Jam")
        onClicked: panel.opened ? panel.close() : panel.open()
    }

    T.Popup {
        id: panel
        objectName: "jamPanel"
        width: 320
        // Above the button, centred on it, kept inside the window.
        x: Math.round((root.width - width) / 2)
        y: -height - Theme.spacing.s
        margins: Theme.spacing.s
        padding: Theme.spacing.m
        focus: true
        closePolicy: T.Popup.CloseOnEscape | T.Popup.CloseOnPressOutsideParent
        implicitHeight: contentItem.implicitHeight + topPadding + bottomPadding
        onOpened: if (!Jam.active) roomName.forceActiveFocus()

        background: Surface { radius: Theme.radius.l; elevated: true; solid: true; tint: Theme.tooltip }
        transformOrigin: T.Popup.Bottom
        enter: Transition {
            NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.fast; easing.type: Easing.OutCubic }
            NumberAnimation { property: "scale"; from: 0.96; to: 1; duration: Theme.motion.normal; easing.type: Easing.OutCubic }
        }
        exit: Transition { NumberAnimation { property: "opacity"; from: 1; to: 0; duration: Theme.motion.fast } }

        contentItem: Column {
            spacing: Theme.spacing.s

            // --- Not in a Jam: start one ---
            Column {
                width: parent.width
                spacing: Theme.spacing.s
                visible: !Jam.active
                Label { role: "title"; text: qsTr("Start a Jam") }
                Label {
                    width: parent.width
                    wrapMode: Text.Wrap
                    secondary: true
                    text: root.hasServer ? qsTr("Listen together: friends join with your link, everyone hears the same song at the same moment, and anyone can add songs.")
                                         : qsTr("Set a Jam server in Settings first.")
                }
                TextField {
                    id: roomName
                    objectName: "jamRoomName"
                    width: parent.width
                    visible: root.hasServer
                    enabled: Jam.connection !== "connecting"
                    placeholderText: qsTr("Room name (optional)")
                    maximumLength: 80
                    Accessible.name: qsTr("Room name")
                    onAccepted: if (startButton.enabled) root.startJam()
                }
                Toggle {
                    id: seedToggle
                    objectName: "jamSeed"
                    width: parent.width
                    visible: root.hasServer
                    enabled: root.hasSong && Jam.connection !== "connecting"
                    checked: true
                    text: qsTr("Begin with this song")
                    info: qsTr("Adds the song that's playing as the Jam's first song. It starts again from the top so everyone hears it together.")
                }
                Row {
                    spacing: Theme.spacing.s
                    Button {
                        id: startButton
                        objectName: "jamStart"
                        visible: root.hasServer
                        enabled: Jam.connection !== "connecting"
                        iconName: "jam"
                        text: qsTr("Start")
                        onClicked: root.startJam()
                    }
                    Button {
                        variant: "tonal"
                        text: root.hasServer ? qsTr("Join with a link") : qsTr("Open Settings")
                        onClicked: {
                            if (root.hasServer) {
                                root.openJamPage()
                            } else {
                                panel.close()
                                PlayerUi.lyricsFullScreen = false
                                PlayerUi.nowPlayingOpen = false
                                if (PlayerUi.router)
                                    PlayerUi.router.go("settings", {})
                            }
                        }
                    }
                    Spinner {
                        anchors.verticalCenter: parent.verticalCenter
                        size: 20
                        visible: Jam.connection === "connecting"
                    }
                }
            }

            // --- In a Jam ---
            Column {
                width: parent.width
                spacing: Theme.spacing.s
                visible: Jam.active
                Row {
                    spacing: Theme.spacing.s
                    width: parent.width
                    Label {
                        role: "title"
                        width: Math.min(implicitWidth, parent.width - hostPill.width - Theme.spacing.s)
                        elide: Text.ElideRight
                        text: Jam.roomName !== "" ? Jam.roomName : qsTr("Jam")
                    }
                    JamPill { id: hostPill; anchors.verticalCenter: parent.verticalCenter; visible: Jam.isHost; text: qsTr("Host") }
                }
                Label {
                    width: parent.width
                    secondary: true
                    wrapMode: Text.Wrap
                    text: {
                        if (Jam.connection === "reconnecting")
                            return qsTr("Reconnecting…")
                        const n = Jam.participants.length
                        return n === 1 ? qsTr("Just you so far: share the link") : qsTr("%1 people listening").arg(n)
                    }
                }
                Row {
                    spacing: Theme.spacing.s
                    Button {
                        objectName: "jamCopyLink"
                        iconName: "copy"
                        text: qsTr("Copy link")
                        enabled: Jam.shareLink !== ""
                        onClicked: Jam.copyLink()
                    }
                    Button { variant: "tonal"; text: qsTr("Open Jam"); onClicked: root.openJamPage() }
                    Button {
                        objectName: "jamLeave"
                        variant: "text"
                        text: qsTr("Leave")
                        onClicked: {
                            Jam.leave()
                            panel.close()
                        }
                    }
                }
            }
        }
    }
}
