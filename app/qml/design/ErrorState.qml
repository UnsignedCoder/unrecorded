import QtQuick
import YtmDesktop

// A failed load with a way out (plan 7.14): icon, message, optional detail and a Retry button.
// Pages show it in place of their content: ErrorState { text: ...; detail: model.error; onRetry: model.reload() }.
Column {
    id: root
    property string text: qsTr("Couldn't load this page")
    property string detail: ""
    property bool retryable: true
    signal retry()

    spacing: Theme.spacing.s
    Accessible.role: Accessible.AlertMessage
    Accessible.name: text + (detail !== "" ? ": " + detail : "")

    Row {
        spacing: Theme.spacing.s
        Icon { name: "warning"; size: 20; color: Theme.danger; anchors.verticalCenter: parent.verticalCenter }
        Label { role: "title"; text: root.text; anchors.verticalCenter: parent.verticalCenter }
    }
    Label {
        visible: root.detail !== ""
        width: Math.min(560, root.parent ? root.parent.width : 560)
        wrapMode: Text.Wrap
        secondary: true
        role: "caption"
        text: root.detail
    }
    Label {
        visible: !EngineBridge.online
        secondary: true
        role: "caption"
        text: qsTr("You're offline. It will work again once you're back online.")
    }
    Button {
        visible: root.retryable
        variant: "tonal"
        iconName: "repeat"
        text: qsTr("Retry")
        onClicked: root.retry()
    }
}
