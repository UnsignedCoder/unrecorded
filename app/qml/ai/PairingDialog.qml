import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// "New AI client" (ADR-0013, ADR-0114). Shows the verified program that started the connector,
// its full path and its signer: never the name the client calls itself. Deny is focused and is
// what Enter and Esc do; Allow is disabled for 700 ms. No answer in 2 minutes = deny.
T.Popup {
    id: dialog
    objectName: "aiPairingDialog"
    readonly property var request: Ai.pairing
    readonly property bool active: request.requestId !== undefined

    parent: T.Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(520, parent ? parent.width - 48 : 520)
    modal: true
    focus: true
    onActiveChanged: active ? open() : close()
    padding: Theme.spacing.xl
    closePolicy: T.Popup.CloseOnEscape
    onClosed: if (active) Ai.answerPairing(false)
    onOpened: denyPairing.forceActiveFocus()
    Accessible.role: Accessible.Dialog
    Accessible.name: qsTr("New AI app wants to connect")

    background: Rectangle {
        radius: Theme.radius.l
        color: Theme.surfaceRaised
        border.color: dialog.request.signed ? Theme.divider : Theme.danger
    }
    T.Overlay.modal: Rectangle { color: Theme.overlay }

    contentItem: Column {
        spacing: Theme.spacing.m
        Label { role: "title"; width: parent.width; wrapMode: Text.WordWrap; text: qsTr("A new AI app wants to connect to Unrecorded") }
        Label { width: parent.width; wrapMode: Text.WordWrap; text: dialog.request.name || "" }
        Label { width: parent.width; wrapMode: Text.WrapAnywhere; role: "caption"; secondary: true; text: dialog.request.image || "" }
        Label {
            width: parent.width
            wrapMode: Text.WordWrap
            color: dialog.request.signed ? Theme.textSecondary : Theme.danger
            text: dialog.request.signed ? qsTr("Signed by %1").arg(dialog.request.signer) : qsTr("This program isn't signed. Allow it only if you started it yourself.")
        }
        Label {
            width: parent.width
            wrapMode: Text.WordWrap
            secondary: true
            text: qsTr("If you allow it, it can read your listening stats and queue and ask to change your music. Each change still needs your approval. You can switch it off or forget it in Settings > AI.")
        }
        Flow {
            width: parent.width
            spacing: Theme.spacing.s
            layoutDirection: Qt.RightToLeft
            Button {
                id: denyPairing
                objectName: "aiPairingDeny"
                text: qsTr("Don't allow")
                variant: "filled"
                focus: true
                Keys.onReturnPressed: clicked()
                Keys.onEnterPressed: clicked()
                onClicked: Ai.answerPairing(false)
            }
            Button {
                objectName: "aiPairingAllow"
                text: qsTr("Allow")
                variant: "tonal"
                enabled: Ai.allowUnlocked
                Accessible.name: qsTr("Allow %1 to connect").arg(dialog.request.name || "")
                onClicked: Ai.answerPairing(true)
            }
        }
    }
}
