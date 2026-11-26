import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// Themed single-line text input (playlist names, the Jam server URL). `error` shows a red outline.
T.TextField {
    id: control
    property bool error: false

    implicitWidth: 320
    implicitHeight: 40
    leftPadding: Theme.spacing.m
    rightPadding: Theme.spacing.m
    verticalAlignment: TextInput.AlignVCenter
    color: Theme.textPrimary
    selectionColor: Theme.accent
    selectedTextColor: Theme.accentText
    placeholderTextColor: Theme.textSecondary
    font.family: Theme.fontFamily
    font.pixelSize: Theme.font.body
    maximumLength: 2048
    selectByMouse: true
    /** Accessible name when the visible label sits outside the control (a settings row's title), 9.8. */
    property string accessibleName: ""
    Accessible.name: accessibleName !== "" ? accessibleName : placeholderText
    Accessible.role: Accessible.EditableText

    background: Rectangle {
        radius: Theme.radius.m
        color: Theme.surface
        border.width: control.activeFocus || control.error ? 2 : 1
        border.color: control.error ? Theme.danger : control.activeFocus ? Theme.focus : Theme.divider
    }
    // Templates' TextField leaves the placeholder to the style.
    Text {
        textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
        x: control.leftPadding
        width: control.width - control.leftPadding - control.rightPadding
        height: control.height
        verticalAlignment: Text.AlignVCenter
        visible: control.text === "" && !control.preeditText
        text: control.placeholderText
        color: control.placeholderTextColor
        font: control.font
        elide: Text.ElideRight
    }
}
