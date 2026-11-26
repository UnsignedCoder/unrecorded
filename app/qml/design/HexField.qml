import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// Hex colour input for one theme token. Validates as you type (#RGB, #RRGGBB, #AARRGGBB) and
// applies on Enter / focus loss; invalid input turns the border red and isn't applied.
T.TextField {
    id: control
    property string token
    readonly property bool valid: /^#([0-9a-fA-F]{3}|[0-9a-fA-F]{6}|[0-9a-fA-F]{8})$/.test(text)

    implicitWidth: 130
    implicitHeight: 32
    leftPadding: Theme.spacing.s
    rightPadding: Theme.spacing.s
    verticalAlignment: TextInput.AlignVCenter
    maximumLength: 9
    color: Theme.textPrimary
    selectionColor: Theme.accent
    selectedTextColor: Theme.accentText
    font.family: "Consolas"
    font.pixelSize: Theme.font.body
    text: ThemeManager.colorOf(token)
    Accessible.name: token + qsTr(" colour")
    validator: RegularExpressionValidator { regularExpression: /#[0-9a-fA-F]{0,8}/ }

    function commit() {
        if (valid && text.toLowerCase() !== ThemeManager.colorOf(token).toLowerCase())
            ThemeManager.setColor(token, text)
    }
    onAccepted: commit()
    onEditingFinished: commit()
    Connections {
        target: ThemeManager
        function onCurrentChanged() { if (!control.activeFocus) control.text = ThemeManager.colorOf(control.token) }
    }

    background: Rectangle {
        radius: Theme.radius.s
        color: Theme.surface
        border.width: 1
        border.color: control.valid ? (control.activeFocus ? Theme.focus : Theme.divider) : Theme.danger
    }
}
