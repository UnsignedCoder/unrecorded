import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// Modal dialog with a title, content and up to two actions. Esc closes it (= reject).
T.Dialog {
    id: control
    property string acceptText: qsTr("OK")
    property string rejectText: qsTr("Cancel")
    property bool destructive: false

    anchors.centerIn: T.Overlay.overlay
    modal: true
    focus: true
    width: Math.min(480, T.Overlay.overlay ? T.Overlay.overlay.width - 48 : 480)
    // Templates leave the height to the style: without this a tall content (a list) overflows a 0-high dialog.
    implicitHeight: implicitContentHeight + topPadding + bottomPadding + implicitHeaderHeight + implicitFooterHeight
    padding: Theme.spacing.xl
    topPadding: Theme.spacing.l
    font.family: Theme.fontFamily
    closePolicy: T.Popup.CloseOnEscape | T.Popup.CloseOnPressOutside

    header: Text {
        textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
        text: control.title
        visible: control.title !== ""
        leftPadding: Theme.spacing.xl
        topPadding: Theme.spacing.xl
        color: Theme.textPrimary
        font.family: Theme.fontFamily
        font.pixelSize: Theme.font.title + 2
        font.weight: Font.Bold
    }
    footer: Row {
        layoutDirection: Qt.RightToLeft
        spacing: Theme.spacing.s
        padding: Theme.spacing.l
        Button {
            text: control.acceptText
            variant: "filled"
            onClicked: control.accept()
        }
        Button {
            visible: control.rejectText !== ""
            text: control.rejectText
            variant: "text"
            onClicked: control.reject()
        }
    }
    background: Surface {
        radius: Theme.radius.l
        elevated: true
        edgeColor: control.destructive ? Theme.danger : Theme.hairline
    }
    T.Overlay.modal: Rectangle {
        color: Theme.overlay
        Behavior on opacity { NumberAnimation { duration: Theme.motion.normal } }
    }
    // Rises slightly as it fades in (ADR-0150), quick to leave.
    enter: Transition {
        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.normal; easing.type: Easing.OutCubic }
        NumberAnimation { property: "scale"; from: 0.95; to: 1; duration: Theme.motion.normal; easing.type: Easing.OutCubic }
    }
    exit: Transition {
        NumberAnimation { property: "opacity"; from: 1; to: 0; duration: Theme.motion.fast }
        NumberAnimation { property: "scale"; from: 1; to: 0.98; duration: Theme.motion.fast }
    }
}
