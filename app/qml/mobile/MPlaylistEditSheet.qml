import QtQuick
import YtmDesktop

// Edit a playlist of yours (14.6 detail page): its name and who can see it, in a bottom sheet
// the collection page owns. Save calls the model's rename() and setPrivacy() only for what
// changed; an empty name keeps Save disabled. Opens at full height (the keyboard needs room).
MPageSheet {
    id: sheet
    /** The page's CollectionPageModel (or its stand-in). */
    property var model: null
    readonly property var privacyOptions: [
        { key: "PRIVATE", label: qsTr("Private") },
        { key: "UNLISTED", label: qsTr("Unlisted") },
        { key: "PUBLIC", label: qsTr("Public") }
    ]
    property string privacy: ""
    readonly property bool canSave: nameField.text.trim() !== ""

    title: qsTr("Edit playlist")
    startFull: true

    function openFor(origin) {
        const h = model ? model.header || {} : {}
        nameField.text = h.title || ""
        privacy = h.privacy || "PRIVATE"
        open(origin)
        Qt.callLater(() => nameField.input.forceActiveFocus())
    }
    function save() {
        if (!model || !canSave)
            return
        const h = model.header || {}
        const name = nameField.text.trim()
        if (name !== h.title)
            model.rename(name)
        if (privacy !== (h.privacy || "") && privacy !== "")
            model.setPrivacy(privacy)
        dismiss()
    }

    Column {
        x: MTokens.space.xl
        width: parent.width - 2 * MTokens.space.xl
        spacing: MTokens.space.l
        bottomPadding: MTokens.space.l
        MText {
            width: parent.width
            role: "titleSmall"
            text: sheet.title
            wrapMode: Text.Wrap
            Accessible.role: Accessible.Heading
            Accessible.name: text
            Accessible.ignored: false
        }
        MTextField {
            id: nameField
            objectName: "playlistNameField"
            width: parent.width
            label: qsTr("Name")
            placeholder: qsTr("Playlist name")
            onAccepted: sheet.save()
        }
        MText {
            width: parent.width
            role: "caption"
            secondary: true
            text: qsTr("Who can see it")
            wrapMode: Text.Wrap
        }
        Flow {
            width: parent.width
            spacing: MTokens.space.s
            Repeater {
                model: sheet.privacyOptions
                delegate: MChip {
                    required property var modelData
                    objectName: "privacy_" + modelData.key
                    text: modelData.label
                    checkable: true
                    checked: sheet.privacy === modelData.key
                    Accessible.role: Accessible.RadioButton
                    onClicked: sheet.privacy = modelData.key
                }
            }
        }
        Flow {
            width: parent.width
            spacing: MTokens.space.s
            layoutDirection: Qt.RightToLeft
            MButton {
                objectName: "playlistEditSave"
                text: qsTr("Save")
                enabled: sheet.canSave
                onClicked: sheet.save()
            }
            MButton {
                variant: "text"
                text: qsTr("Cancel")
                onClicked: sheet.dismiss()
            }
        }
    }
}
