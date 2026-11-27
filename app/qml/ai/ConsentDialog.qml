import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// The AI consent dialog (plan 13.5, AI_AND_MCP "Consent gate"). It shows only what the app
// computed: the verified client, an app-written summary, the songs from Unrecorded's own metadata
// and the queue before and after. Never any text the AI wrote.
// - Deny has the focus and is what Enter and Esc do.
// - Allow buttons stay disabled for 700 ms (Ai.allowUnlocked); the engine ignores an early Allow too.
// - No answer: the engine denies at the timeout and closes the dialog.
T.Popup {
    id: dialog
    objectName: "aiConsentDialog"
    readonly property var request: Ai.consent
    readonly property bool active: request.promptId !== undefined

    parent: T.Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(560, parent ? parent.width - 48 : 560)
    height: Math.min(implicitHeight, parent ? parent.height - 48 : 640)
    modal: true
    focus: true
    // open()/close() instead of a visible binding: closing a Popup would break the binding.
    onActiveChanged: active ? open() : close()
    padding: Theme.spacing.xl
    closePolicy: T.Popup.CloseOnEscape
    onClosed: if (active) Ai.answerConsent("deny") // Esc = deny
    onOpened: denyButton.forceActiveFocus()

    Accessible.role: Accessible.Dialog
    Accessible.name: qsTr("AI change request from %1").arg(request.client || "")

    background: Rectangle {
        radius: Theme.radius.l
        color: Theme.surfaceRaised
        border.color: dialog.request.replaces ? Theme.danger : Theme.divider
    }
    T.Overlay.modal: Rectangle { color: Theme.overlay }

    component TrackList: Column {
        property var rows: []
        property string heading
        width: parent ? parent.width : 400
        spacing: 2
        Label { role: "caption"; secondary: true; text: parent.heading; visible: parent.rows.length > 0 }
        Repeater {
            model: parent.rows
            delegate: Label {
                required property var modelData
                required property int index
                width: parent ? parent.width : 400
                elide: Text.ElideRight
                text: (index + 1) + ". " + modelData.title + (modelData.artists !== "" ? " · " + modelData.artists : "") + (modelData.duration !== "" ? "  " + modelData.duration : "")
            }
        }
    }

    contentItem: Flickable {
        implicitHeight: body.implicitHeight
        contentHeight: body.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        Column {
            id: body
            width: parent.width
            spacing: Theme.spacing.m
            Label { role: "title"; width: parent.width; wrapMode: Text.WordWrap; text: qsTr("%1 wants to change your music").arg(dialog.request.client || "") }
            Label { width: parent.width; wrapMode: Text.WordWrap; text: dialog.request.summary || "" }
            Label {
                visible: dialog.request.jamWarning === true
                width: parent.width
                wrapMode: Text.WordWrap
                color: Theme.danger
                text: qsTr("You're hosting a Jam: everyone in it hears this change.")
            }
            Label {
                visible: dialog.request.replaces === true
                width: parent.width
                wrapMode: Text.WordWrap
                color: Theme.danger
                text: qsTr("This replaces %1 upcoming songs. You can undo it afterwards.").arg(dialog.request.removed || 0)
            }
            TrackList { heading: qsTr("Songs to add"); rows: dialog.request.tracks || [] }
            TrackList { heading: qsTr("Up next now"); rows: dialog.request.before || [] }
            TrackList { heading: qsTr("Up next after the change"); rows: dialog.request.after || [] }
            Label {
                width: parent.width
                wrapMode: Text.WordWrap
                role: "caption"
                secondary: true
                text: qsTr("Titles come from Unrecorded's own data. The AI's reasons aren't shown here on purpose.")
            }
            Flow {
                width: parent.width
                spacing: Theme.spacing.s
                layoutDirection: Qt.RightToLeft
                Button {
                    id: denyButton
                    objectName: "aiConsentDeny"
                    text: qsTr("Deny")
                    variant: "filled"
                    focus: true
                    Accessible.name: qsTr("Deny the change")
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                    onClicked: Ai.answerConsent("deny")
                }
                Button {
                    objectName: "aiConsentAllowOnce"
                    text: qsTr("Allow once")
                    variant: "tonal"
                    enabled: Ai.allowUnlocked
                    Accessible.name: qsTr("Allow this change once")
                    onClicked: Ai.answerConsent("once")
                }
                Button {
                    objectName: "aiConsentAllowGrant"
                    visible: dialog.request.grantOffered === true
                    text: qsTr("Allow for this session (%1)").arg(dialog.request.grantText || "")
                    variant: "text"
                    enabled: Ai.allowUnlocked
                    Accessible.name: qsTr("Allow this kind of change for this session, %1").arg(dialog.request.grantText || "")
                    onClicked: Ai.answerConsent("grant")
                }
            }
        }
    }
}
