import QtQuick
import YtmDesktop

// A one-line text field for sheets (14.6.3: a playlist's name): 56 dp, outlined, with its label
// above it rather than inside (it stays readable at 200 %). Plain text only; `accepted()` on
// Enter. The label is the field's accessible name.
FocusScope {
    id: root
    property alias text: input.text
    property string label: ""
    property string placeholder: ""
    property int maximumLength: 150
    readonly property alias input: input
    signal accepted()

    implicitWidth: 320
    implicitHeight: caption.height + MTokens.space.xs + box.height
    Accessible.role: Accessible.EditableText
    Accessible.name: label
    Accessible.description: placeholder

    MText {
        id: caption
        width: parent.width
        visible: root.label !== ""
        height: root.label !== "" ? implicitHeight : 0
        role: "caption"
        secondary: true
        text: root.label
        wrapMode: Text.Wrap
        maximumLineCount: 2
    }
    Rectangle {
        id: box
        y: caption.height + (root.label !== "" ? MTokens.space.xs : 0)
        width: parent.width
        height: Math.max(56, input.implicitHeight + 2 * MTokens.space.l)
        radius: MTokens.radius.xs
        color: Theme.surface
        border.width: input.activeFocus ? 2 : 1
        border.color: input.activeFocus ? Theme.accent : Theme.divider
        TextInput {
            id: input
            objectName: "textFieldInput"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.leftMargin: MTokens.space.l
            anchors.rightMargin: MTokens.space.l
            anchors.verticalCenter: parent.verticalCenter
            focus: true
            color: Theme.textPrimary
            selectionColor: Theme.accent
            selectedTextColor: Theme.accentText
            font.family: Theme.fontFamily
            font.pixelSize: MTokens.fontSize("titleSmall")
            maximumLength: root.maximumLength
            clip: true
            Accessible.ignored: true
            onAccepted: root.accepted()
            MText {
                anchors.fill: parent
                visible: input.text === "" && !input.activeFocus
                role: "titleSmall"
                font.weight: Font.Normal
                secondary: true
                text: root.placeholder
            }
        }
    }
}
