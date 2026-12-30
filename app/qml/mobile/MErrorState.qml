import QtQuick
import YtmDesktop

// A failed load with a way out (14.6.8, the desktop's 7.14 ErrorState on the phone): icon,
// message, optional detail and a Retry button, centred in the page in place of its content.
// Offline it says so (the retry will work once the phone is back online) and keeps the button:
// a retry is always the user's call. The whole block is one alert for TalkBack; Retry is its
// own 48 dp button after it. Text wraps at any font scale.
//     MErrorState { text: ...; detail: model.error; onRetry: model.reload() }
Column {
    id: root
    property string text: qsTr("Couldn't load this page")
    property string detail: ""
    property bool retryable: true
    /** Offline right now (the shell's MBanner shows the same). */
    property bool offline: !EngineBridge.online
    property string iconName: "warning"
    property string retryText: qsTr("Retry")

    signal retry()

    width: parent ? Math.min(parent.width - 2 * MTokens.space.xl, 480) : 320
    spacing: MTokens.space.s

    Item {
        width: parent.width
        height: msg.implicitHeight
        Accessible.role: Accessible.AlertMessage
        Accessible.name: root.text + (root.detail !== "" ? ". " + root.detail : "") + (hint.visible ? ". " + hint.text : "")
        Column {
            id: msg
            width: parent.width
            spacing: MTokens.space.s
            Icon {
                anchors.horizontalCenter: parent.horizontalCenter
                name: root.offline ? "offline" : root.iconName
                size: 32
                color: root.offline ? Theme.textSecondary : Theme.danger
            }
            MText {
                objectName: "errorTitle"
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                role: "titleSmall"
                text: root.text
                wrapMode: Text.Wrap
                elide: Text.ElideNone
            }
            MText {
                width: parent.width
                visible: root.detail !== ""
                horizontalAlignment: Text.AlignHCenter
                role: "body"
                secondary: true
                text: root.detail
                wrapMode: Text.Wrap
                maximumLineCount: 4
            }
            MText {
                id: hint
                objectName: "errorOfflineHint"
                width: parent.width
                visible: root.offline
                horizontalAlignment: Text.AlignHCenter
                role: "body"
                secondary: true
                text: qsTr("You're offline. It will work again once you're back online.")
                wrapMode: Text.Wrap
                elide: Text.ElideNone
            }
        }
    }
    MButton {
        objectName: "errorRetry"
        visible: root.retryable
        anchors.horizontalCenter: parent.horizontalCenter
        variant: "tonal"
        iconName: "repeat"
        text: root.retryText
        onClicked: root.retry()
    }
}
