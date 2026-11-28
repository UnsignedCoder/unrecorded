import QtQuick
import YtmDesktop

// The Jam (10.7): start or join, share the link, the room's queue ("added by") and people
// (host badge), host controls (play/pause/skip, remove, kick, make host, new link), reactions
// and the chat drawer, plus the sync state ("Resyncing", "Unavailable in your region",
// hard-seek-only). Everything people typed is plain text, and names and pictures are claims
// (ADR-0063): the page says so rather than presenting them as verified accounts.
Item {
    id: page
    required property var router
    /** A join token from a deep link (unrecorded://jam/...): prefills the join field, never auto-joins. */
    property string joinToken: ""

    // Built-in servers by default (ADR-0186); only "custom" needs a URL.
    readonly property bool hasServer: AppSettings.revision >= 0 && (AppSettings.jamServerChoice() !== "custom" || (AppSettings.value("jam.server_url") || "") !== "")
    readonly property bool inRoom: Jam.active

    function formatTime(ms) {
        const s = Math.max(0, Math.floor(ms / 1000))
        return Math.floor(s / 60) + ":" + String(s % 60).padStart(2, "0")
    }

    // --- Not in a Jam: start or join ---
    Flickable {
        anchors.fill: parent
        visible: !page.inRoom
        contentHeight: lobby.height + Theme.spacing.xxl
        clip: true
        Column {
            id: lobby
            x: Theme.spacing.xl
            y: Theme.spacing.l
            width: Math.min(page.width - Theme.spacing.xl * 2, 640)
            spacing: Theme.spacing.l

            Label { role: "display"; text: qsTr("Jam") }
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                secondary: true
                text: qsTr("Listen together: everyone in a Jam hears the same song at the same moment, each with their own YouTube Music account. Anyone can add songs; the host controls playback.")
            }
            Label {
                width: parent.width
                visible: Jam.connection === "ended" && Jam.endReason !== ""
                wrapMode: Text.Wrap
                color: Theme.danger
                text: Jam.endReason
            }

            Rectangle {
                width: parent.width
                height: noServer.implicitHeight + Theme.spacing.l * 2
                visible: !page.hasServer
                radius: Theme.radius.l
                color: Theme.surfaceRaised
                Column {
                    id: noServer
                    x: Theme.spacing.l
                    y: Theme.spacing.l
                    width: parent.width - Theme.spacing.l * 2
                    spacing: Theme.spacing.s
                    Label { role: "title"; text: qsTr("No Jam server yet") }
                    Label {
                        width: parent.width
                        wrapMode: Text.Wrap
                        secondary: true
                        text: qsTr("A Jam runs on a server you choose. There is no default one. Add its address in Settings (everyone in the Jam uses the same server).")
                    }
                    Button { variant: "tonal"; text: qsTr("Open Settings"); onClicked: page.router.go("settings", {}) }
                }
            }

            Column {
                width: parent.width
                spacing: Theme.spacing.s
                enabled: page.hasServer && Jam.connection !== "connecting"
                Label { role: "title"; text: qsTr("Start a Jam") }
                Row {
                    spacing: Theme.spacing.s
                    TextField {
                        id: roomName
                        width: 300
                        placeholderText: qsTr("Room name (optional)")
                        maximumLength: 80
                        Accessible.name: qsTr("Room name")
                        onAccepted: startButton.clicked()
                    }
                    Button { id: startButton; text: qsTr("Start"); iconName: "play"; onClicked: Jam.start(roomName.text.trim()) }
                }
            }

            Column {
                width: parent.width
                spacing: Theme.spacing.s
                enabled: page.hasServer && Jam.connection !== "connecting"
                Label { role: "title"; text: qsTr("Join a Jam") }
                Row {
                    spacing: Theme.spacing.s
                    TextField {
                        id: joinField
                        width: 420
                        placeholderText: qsTr("unrecorded://jam/…")
                        text: page.joinToken !== "" ? "unrecorded://jam/" + page.joinToken : ""
                        error: text.trim() !== "" && Jam.validateJoinInput(text) !== ""
                        Accessible.name: qsTr("Jam link")
                        onAccepted: if (!error) Jam.join(text)
                    }
                    Button {
                        text: qsTr("Join")
                        enabled: joinField.text.trim() !== "" && !joinField.error
                        onClicked: Jam.join(joinField.text)
                    }
                }
                Label {
                    width: parent.width
                    visible: page.joinToken !== ""
                    role: "caption"
                    secondary: true
                    wrapMode: Text.Wrap
                    text: qsTr("You opened a Jam link. Join only if you know who shared it.")
                }
            }
            Row {
                spacing: Theme.spacing.s
                visible: Jam.connection === "connecting"
                Spinner { width: 20; height: 20 }
                Label { text: qsTr("Connecting…") }
            }
        }
    }

    // --- In a Jam ---
    Item {
        anchors.fill: parent
        visible: page.inRoom

        Column {
            id: head
            x: Theme.spacing.xl
            y: Theme.spacing.l
            width: parent.width - Theme.spacing.xl * 2
            spacing: Theme.spacing.s
            Row {
                spacing: Theme.spacing.m
                Label { role: "display"; text: Jam.roomName !== "" ? Jam.roomName : qsTr("Jam") }
                JamPill { anchors.verticalCenter: parent.verticalCenter; visible: Jam.resyncing; tone: "warn"; text: Jam.connection === "reconnecting" ? qsTr("Reconnecting") : qsTr("Resyncing") }
                JamPill { anchors.verticalCenter: parent.verticalCenter; visible: Jam.isHost; text: qsTr("You're the host") }
                JamPill {
                    anchors.verticalCenter: parent.verticalCenter
                    visible: Jam.hardSeekOnly
                    text: qsTr("Basic sync (backup player)")
                    HoverHandler { id: hover }
                    ToolTip { visible: hover.hovered; text: qsTr("The backup player can't fine-tune its speed, so this PC catches up by jumping instead.") }
                }
            }
            Row {
                spacing: Theme.spacing.s
                Label { anchors.verticalCenter: parent.verticalCenter; secondary: true; text: Jam.shareLink }
                Button { variant: "tonal"; iconName: "copy"; text: qsTr("Copy link"); enabled: Jam.shareLink !== ""; onClicked: Jam.copyLink() }
                Button { variant: "tonal"; iconName: "link"; text: qsTr("New link"); visible: Jam.isHost; onClicked: confirmRotate.open() }
                Button { variant: "tonal"; iconName: "close"; text: qsTr("Leave"); onClicked: Jam.leave() }
                IconButton { iconName: "lyrics"; toolTip: qsTr("Chat"); Accessible.name: qsTr("Open chat"); onClicked: chat.open = !chat.open }
            }
            // The server line (ADR-0190): built-in servers prove their key before anything is sent;
            // a custom server without a pinned key is TLS only, and the page says so plainly.
            Row {
                spacing: Theme.spacing.s
                visible: Jam.serverLabel !== ""
                Label {
                    anchors.verticalCenter: parent.verticalCenter
                    role: "caption"
                    secondary: true
                    text: qsTr("Server: %1").arg(Jam.serverLabel)
                }
                JamPill {
                    anchors.verticalCenter: parent.verticalCenter
                    visible: Jam.serverTrust === "verified"
                    text: qsTr("Verified")
                    HoverHandler { id: verifiedHover }
                    ToolTip {
                        visible: verifiedHover.hovered
                        text: qsTr("This server proved it holds the key built into Unrecorded (key %1).").arg(Jam.serverKeyFingerprint)
                    }
                }
                JamPill {
                    anchors.verticalCenter: parent.verticalCenter
                    visible: Jam.serverTrust === "verifying"
                    text: qsTr("Verifying server…")
                }
                JamPill {
                    anchors.verticalCenter: parent.verticalCenter
                    visible: Jam.serverTrust === "unverified"
                    text: qsTr("Unverified server")
                    HoverHandler { id: unverifiedHover }
                    ToolTip {
                        visible: unverifiedHover.hovered
                        text: qsTr("No key is pinned for this custom server, so only its TLS certificate is checked. Pin its key (setting jam.server_key) to verify it.")
                    }
                }
            }
        }

        // Now playing + host transport + reactions.
        Rectangle {
            id: nowCard
            anchors.top: head.bottom
            anchors.topMargin: Theme.spacing.l
            x: Theme.spacing.xl
            width: parent.width - Theme.spacing.xl * 2 - (chat.open ? chat.width : 0)
            height: 112
            radius: Theme.radius.l
            color: Theme.surfaceRaised
            Artwork {
                id: nowArt
                x: Theme.spacing.m
                anchors.verticalCenter: parent.verticalCenter
                width: 88
                height: 88
                url: Jam.nowPlaying.thumbnail || ""
                sizePx: 120
            }
            Column {
                anchors.left: nowArt.right
                anchors.leftMargin: Theme.spacing.m
                anchors.right: controls.left
                anchors.verticalCenter: parent.verticalCenter
                spacing: 2
                Label { width: parent.width; role: "title"; text: Jam.nowPlaying.title || qsTr("Nothing playing") }
                Label { width: parent.width; secondary: true; text: Jam.nowPlaying.artist || (Jam.isHost ? qsTr("Add songs: it starts by itself") : qsTr("Waiting for the host")) }
                Label {
                    width: parent.width
                    visible: !!Jam.nowPlaying.addedBy
                    role: "caption"
                    secondary: true
                    text: qsTr("Added by %1").arg(Jam.nowPlaying.addedBy || "")
                }
                Label {
                    width: parent.width
                    visible: Jam.unavailableHere
                    role: "caption"
                    color: Theme.danger
                    text: qsTr("Unavailable in your region: muted here, the others keep listening")
                }
            }
            Row {
                id: controls
                anchors.right: parent.right
                anchors.rightMargin: Theme.spacing.m
                anchors.verticalCenter: parent.verticalCenter
                spacing: Theme.spacing.s
                visible: Jam.isHost
                IconButton {
                    iconName: Jam.nowPlaying.playing ? "pause" : "play"
                    toolTip: Jam.nowPlaying.playing ? qsTr("Pause for everyone") : qsTr("Play for everyone")
                    Accessible.name: toolTip
                    onClicked: Jam.nowPlaying.playing ? Jam.pause() : Jam.play()
                }
                IconButton { iconName: "skip-next"; toolTip: qsTr("Skip for everyone"); Accessible.name: toolTip; onClicked: Jam.skip() }
            }
        }

        Flow {
            id: reactionsRow
            anchors.top: nowCard.bottom
            anchors.topMargin: Theme.spacing.s
            x: Theme.spacing.xl
            width: nowCard.width
            spacing: Theme.spacing.xs
            Repeater {
                model: Jam.reactionSet
                delegate: Chip {
                    required property string modelData
                    checkable: false
                    text: modelData
                    Accessible.name: qsTr("React %1").arg(modelData)
                    onClicked: Jam.react(modelData)
                }
            }
        }

        // Queue (left) and people (right).
        Row {
            anchors.top: reactionsRow.bottom
            anchors.topMargin: Theme.spacing.l
            anchors.bottom: parent.bottom
            x: Theme.spacing.xl
            width: nowCard.width
            spacing: Theme.spacing.l

            Column {
                width: (parent.width - parent.spacing) * 0.6
                height: parent.height
                spacing: Theme.spacing.s
                Label { role: "title"; text: qsTr("Up next (%1)").arg(Jam.queue.length) }
                Label {
                    visible: Jam.queue.length === 0
                    secondary: true
                    wrapMode: Text.Wrap
                    width: parent.width
                    text: qsTr("Add songs from any page: open a song's menu and choose \"Add to Jam\".")
                }
                ListView {
                    id: queueList
                    width: parent.width
                    height: parent.height - 40
                    clip: true
                    model: Jam.queue
                    delegate: Item {
                        required property var modelData
                        required property int index
                        width: queueList.width
                        height: 56
                        Artwork { id: art; width: 40; height: 40; anchors.verticalCenter: parent.verticalCenter; url: modelData.thumbnail || ""; sizePx: 60 }
                        Column {
                            anchors.left: art.right
                            anchors.leftMargin: Theme.spacing.m
                            anchors.right: removeButton.left
                            anchors.verticalCenter: parent.verticalCenter
                            Label { width: parent.width; text: modelData.title }
                            Label { width: parent.width; role: "caption"; secondary: true; text: qsTr("%1 · added by %2 · %3").arg(modelData.artist).arg(modelData.addedBy).arg(page.formatTime(modelData.durationMs)) }
                        }
                        IconButton {
                            id: removeButton
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            visible: Jam.isHost
                            iconName: "remove"
                            toolTip: qsTr("Remove from the Jam")
                            Accessible.name: qsTr("Remove %1").arg(modelData.title)
                            onClicked: Jam.removeItem(modelData.itemId)
                        }
                    }
                }
            }

            Column {
                width: (parent.width - parent.spacing) * 0.4
                height: parent.height
                spacing: Theme.spacing.s
                Label { role: "title"; text: qsTr("People (%1)").arg(Jam.participants.length) }
                Label {
                    width: parent.width
                    wrapMode: Text.Wrap
                    role: "caption"
                    secondary: true
                    text: qsTr("Names and pictures are what each person says about themselves, not verified accounts.")
                }
                ListView {
                    id: people
                    width: parent.width
                    height: parent.height - 80
                    clip: true
                    model: Jam.participants
                    delegate: Item {
                        required property var modelData
                        width: people.width
                        height: 48
                        Artwork { id: avatar; width: 32; height: 32; round: true; anchors.verticalCenter: parent.verticalCenter; url: modelData.avatar || ""; sizePx: 48 }
                        Column {
                            anchors.left: avatar.right
                            anchors.leftMargin: Theme.spacing.m
                            anchors.right: actions.left
                            anchors.verticalCenter: parent.verticalCenter
                            Label { width: parent.width; text: modelData.isSelf ? qsTr("%1 (you)").arg(modelData.name) : modelData.name }
                            Label { visible: modelData.isHost; role: "caption"; color: Theme.accent; text: qsTr("Host") }
                        }
                        Row {
                            id: actions
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            visible: Jam.isHost && !modelData.isSelf
                            IconButton { iconName: "person"; toolTip: qsTr("Make host"); Accessible.name: qsTr("Make %1 the host").arg(modelData.name); onClicked: Jam.transferHost(modelData.id) }
                            IconButton {
                                iconName: "close"
                                toolTip: qsTr("Remove from the Jam")
                                Accessible.name: qsTr("Remove %1").arg(modelData.name)
                                onClicked: { confirmKick.targetId = modelData.id; confirmKick.targetName = modelData.name; confirmKick.open() }
                            }
                        }
                    }
                }
            }
        }

        JamReactionLayer { anchors.fill: parent }

        JamChatDrawer {
            id: chat
            anchors.top: parent.top
            anchors.bottom: parent.bottom
        }
    }

    Dialog {
        id: confirmKick
        property string targetId
        property string targetName
        title: qsTr("Remove %1?").arg(targetName)
        acceptText: qsTr("Remove")
        destructive: true
        Label {
            width: 360
            wrapMode: Text.Wrap
            text: qsTr("They can't rejoin with this link from this PC. To keep them out for good, make a new link afterwards.")
        }
        onAccepted: Jam.kick(targetId)
    }

    Dialog {
        id: confirmRotate
        title: qsTr("Make a new link?")
        acceptText: qsTr("New link")
        Label {
            width: 360
            wrapMode: Text.Wrap
            text: qsTr("The old link stops working for anyone new. Everyone who already joined can still get back in if their connection drops.")
        }
        onAccepted: Jam.rotateLink()
    }
}
