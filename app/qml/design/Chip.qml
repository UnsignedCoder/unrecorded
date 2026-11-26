import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// Filter/mood chip; `checked` shows the selected state (search filters, mood chips).
T.Button {
    id: control
    checkable: true
    implicitWidth: implicitContentWidth + leftPadding + rightPadding
    implicitHeight: 32
    leftPadding: Theme.spacing.m
    rightPadding: Theme.spacing.m
    font.family: Theme.fontFamily
    font.pixelSize: Theme.font.body
    focusPolicy: Qt.StrongFocus
    // Enter/Return activate like Space (Qt Quick only maps Space on Windows), plan 9.8.
    Keys.onReturnPressed: (event) => { control.click(); event.accepted = true }
    Keys.onEnterPressed: (event) => { control.click(); event.accepted = true }
    Accessible.name: text
    Accessible.checkable: true
    Accessible.checked: checked

    contentItem: Text {
        textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
        text: control.text
        font: control.font
        color: control.checked ? Theme.background : Theme.textPrimary
        verticalAlignment: Text.AlignVCenter
    }
    background: Rectangle {
        radius: Theme.radius.m
        color: control.checked ? Theme.textPrimary : control.hovered ? Theme.pressed : Theme.surfaceRaised
        Behavior on color { ColorAnimation { duration: Theme.motion.fast } }
        FocusRing { shown: control.activeFocus; radius: Theme.radius.m + 2 }
    }
}
