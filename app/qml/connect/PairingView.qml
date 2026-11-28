pragma ComponentBehavior: Bound
import QtQuick
import YtmDesktop

// Pairing a device (ADR-0202), both sides. The inviting computer shows the one-time code and a QR
// of the phone remote's address with the code in the fragment; when someone types it, both screens
// show the same 6-digit check code and the user approves here. On the new device the same view
// says "Joining..." and then shows the check code to compare. Names are claims: plain text.
Column {
    id: root
    spacing: Theme.spacing.s
    readonly property var p: Connect.pairing
    readonly property string stage: p.stage || "none"

    /** Seconds until the code stops working (ticks while shown). */
    property int secondsLeft: 0
    Timer {
        running: root.stage === "code"
        interval: 1000
        repeat: true
        triggeredOnStart: true
        onTriggered: root.secondsLeft = Math.max(0, Math.round(((root.p.expiresAtMs || 0) - Date.now()) / 1000))
    }

    // --- Inviter: the code ---
    Column {
        width: parent.width
        spacing: Theme.spacing.s
        visible: root.stage === "starting" || root.stage === "code"
        Label { role: "title"; text: qsTr("Add a device") }
        Label {
            width: parent.width
            wrapMode: Text.Wrap
            secondary: true
            text: qsTr("On another computer: Devices, then \"Join with a code\". On a phone: scan the code, or open %1 and type it.").arg(Connect.remoteUrl)
        }
        Row {
            spacing: Theme.spacing.m
            visible: root.stage === "code"
            QrView { objectName: "connectQr"; rows: root.p.qrRows || []; width: 150; height: 150 }
            Column {
                anchors.verticalCenter: parent.verticalCenter
                spacing: Theme.spacing.xs
                Label {
                    objectName: "connectCode"
                    role: "headline"
                    font.letterSpacing: 2
                    text: root.p.code || ""
                    Accessible.name: qsTr("Pairing code %1").arg(text)
                }
                Label {
                    role: "caption"
                    secondary: true
                    text: root.secondsLeft > 0 ? qsTr("Works once, for %1:%2").arg(Math.floor(root.secondsLeft / 60)).arg(String(root.secondsLeft % 60).padStart(2, "0")) : qsTr("Expired")
                }
            }
        }
        Spinner { size: 24; visible: root.stage === "starting" }
    }

    // --- Inviter: compare and approve ---
    Column {
        width: parent.width
        spacing: Theme.spacing.s
        visible: root.stage === "requested" || (root.stage === "confirm" && root.p.inviter)
        Label { role: "title"; text: root.stage === "requested" ? qsTr("Someone typed the code…") : qsTr("Let \"%1\" in?").arg(root.p.peerName || "") }
        Label {
            width: parent.width
            wrapMode: Text.Wrap
            secondary: true
            visible: root.stage === "confirm"
            text: qsTr("Only approve if the other device shows the same number. It will see what you play and control your music.")
        }
        Label {
            objectName: "connectSas"
            visible: root.stage === "confirm"
            role: "display"
            font.letterSpacing: 4
            text: root.p.sas || ""
        }
        Row {
            spacing: Theme.spacing.s
            visible: root.stage === "confirm"
            Button { objectName: "connectApprove"; text: qsTr("Same number: let it in"); onClicked: Connect.approvePairing() }
            Button { variant: "tonal"; text: qsTr("Decline"); onClicked: Connect.declinePairing() }
        }
        Spinner { size: 24; visible: root.stage === "requested" }
    }

    // --- Joiner ---
    Column {
        width: parent.width
        spacing: Theme.spacing.s
        visible: root.stage === "joining" || root.stage === "joiner-confirm"
        Label { role: "title"; text: root.stage === "joining" ? qsTr("Joining…") : qsTr("Check the number") }
        Label {
            width: parent.width
            wrapMode: Text.Wrap
            secondary: true
            visible: root.stage === "joiner-confirm"
            text: qsTr("The other device shows a number. If it is this one, approve there.")
        }
        Label { visible: root.stage === "joiner-confirm"; role: "display"; font.letterSpacing: 4; text: root.p.sas || "" }
        Spinner { size: 24; visible: root.stage === "joining" }
    }

    // --- Outcome ---
    Column {
        width: parent.width
        spacing: Theme.spacing.s
        visible: root.stage === "done" || root.stage === "failed"
        Label {
            objectName: "connectPairMessage"
            width: parent.width
            wrapMode: Text.Wrap
            color: root.stage === "failed" ? Theme.danger : Theme.textPrimary
            text: root.p.message || ""
        }
        Button { variant: "tonal"; text: qsTr("OK"); onClicked: Connect.dismissPairing() }
    }

    Button {
        visible: ["starting", "code", "requested", "joining", "joiner-confirm"].indexOf(root.stage) >= 0
        variant: "text"
        text: qsTr("Cancel")
        onClicked: Connect.cancelPairing()
    }
}
