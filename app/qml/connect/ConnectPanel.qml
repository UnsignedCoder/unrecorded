pragma ComponentBehavior: Bound
import QtQuick
import YtmDesktop

// Unrecorded Connect's panel (plan 10.10.5): the user's devices with what each plays, "Play here"
// / "Play on <device>" (a transfer), small controls for the device that plays, adding a device
// (code + QR) or joining with a code, removing one, and leaving the group. Every name and title
// comes from another of the user's devices: plain text (Label is PlainText).
Column {
    id: root
    spacing: Theme.spacing.s
    /** The panel asks its popup to close (after a transfer). */
    signal done()

    readonly property string stage: Connect.pairing.stage || "none"
    readonly property bool pairing: stage !== "none"

    function iconFor(type) {
        return type === "phone" || type === "tablet" ? "phone" : "computer"
    }

    Row {
        width: parent.width
        spacing: Theme.spacing.s
        Label { role: "title"; text: qsTr("Devices") }
        Label {
            anchors.baseline: parent.children[0].baseline
            role: "caption"
            secondary: true
            visible: Connect.hasGroup
            text: Connect.connection === "connected" ? Connect.serverLabel
                  : Connect.connection === "reconnecting" ? qsTr("Reconnecting…") : qsTr("Connecting…")
        }
    }

    PairingView { width: parent.width; visible: root.pairing }

    // --- No group yet ---
    Column {
        width: parent.width
        spacing: Theme.spacing.s
        visible: !root.pairing && !Connect.hasGroup
        Label {
            width: parent.width
            wrapMode: Text.Wrap
            secondary: true
            text: qsTr("Play on your other computers and control them from here, or from your phone. Each device plays with its own YouTube Music account; nothing about your account is shared.")
        }
    }

    // --- The devices ---
    Repeater {
        model: root.pairing ? [] : Connect.devices
        delegate: Rectangle {
            id: row
            required property var modelData
            readonly property bool playsHere: modelData.active
            width: root.width
            height: rowContent.implicitHeight + 2 * Theme.spacing.s
            radius: Theme.radius.s
            color: playsHere ? Theme.hover : "transparent"
            objectName: "connectDevice_" + modelData.name

            Row {
                id: rowContent
                x: Theme.spacing.s
                y: Theme.spacing.s
                width: parent.width - 2 * Theme.spacing.s
                spacing: Theme.spacing.s
                Icon {
                    anchors.verticalCenter: parent.verticalCenter
                    name: root.iconFor(row.modelData.type)
                    size: 22
                    color: row.playsHere ? Theme.accent : Theme.textPrimary
                }
                Column {
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width - 22 - actions.width - 2 * parent.spacing
                    Label {
                        width: parent.width
                        color: row.playsHere ? Theme.accent : Theme.textPrimary
                        text: row.modelData.isSelf ? qsTr("%1 (this computer)").arg(row.modelData.name) : row.modelData.name
                    }
                    Label {
                        width: parent.width
                        role: "caption"
                        secondary: true
                        text: {
                            const d = row.modelData
                            if (!d.canPlay)
                                return qsTr("Remote control")
                            if (!d.title)
                                return d.playsHere ? qsTr("Ready") : qsTr("Idle")
                            return (d.state === "playing" ? qsTr("Playing: %1 · %2") : qsTr("Paused: %1 · %2")).arg(d.title).arg(d.artist || "")
                        }
                    }
                }
                Row {
                    id: actions
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: Theme.spacing.xs
                    Button {
                        objectName: "connectPlayOn_" + row.modelData.name
                        visible: row.modelData.canPlay && !row.playsHere && Connect.activeDeviceId !== ""
                        variant: "tonal"
                        text: row.modelData.isSelf ? qsTr("Play here") : qsTr("Play there")
                        onClicked: {
                            Connect.transferTo(row.modelData.id)
                            root.done()
                        }
                    }
                    IconButton {
                        visible: row.playsHere && !row.modelData.isSelf
                        iconName: row.modelData.state === "playing" ? "pause" : "play"
                        iconSize: 18
                        toolTip: row.modelData.state === "playing" ? qsTr("Pause") : qsTr("Play")
                        onClicked: Connect.remoteTogglePause()
                    }
                    IconButton {
                        visible: row.playsHere && !row.modelData.isSelf
                        iconName: "skip-next"
                        iconSize: 18
                        toolTip: qsTr("Next")
                        onClicked: Connect.remoteNext()
                    }
                    IconButton {
                        visible: !row.modelData.isSelf
                        iconName: "remove"
                        iconSize: 18
                        toolTip: qsTr("Remove %1 from your devices").arg(row.modelData.name)
                        onClicked: Connect.removeDevice(row.modelData.id)
                    }
                }
            }
        }
    }

    // --- Add or join ---
    Column {
        width: parent.width
        spacing: Theme.spacing.s
        visible: !root.pairing
        Row {
            spacing: Theme.spacing.s
            Button {
                objectName: "connectAdd"
                iconName: "add"
                text: qsTr("Add a device")
                onClicked: Connect.addDevice()
            }
            Button {
                variant: "text"
                visible: Connect.hasGroup
                text: qsTr("Leave")
                onClicked: Connect.leaveGroup()
            }
        }
        Row {
            width: parent.width
            spacing: Theme.spacing.s
            TextField {
                id: codeField
                objectName: "connectCodeField"
                width: parent.width - joinButton.width - parent.spacing
                placeholderText: qsTr("Join with a code (ABCD-1234)")
                maximumLength: 12
                error: text !== "" && Connect.validateCode(text) !== ""
                Accessible.name: qsTr("Pairing code")
                onAccepted: if (joinButton.enabled) joinButton.clicked()
            }
            Button {
                id: joinButton
                variant: "tonal"
                text: qsTr("Join")
                enabled: codeField.text !== "" && !codeField.error
                onClicked: {
                    Connect.joinWithCode(codeField.text)
                    codeField.text = ""
                }
            }
        }
    }
}
