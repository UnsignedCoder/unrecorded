import QtQuick
import YtmDesktop

// Bottom-centred stack of short, non-blocking messages (errors from commands, "Added to
// queue", ...). Call show(text[, actionText, onAction]). Each toast fades after 4 s.
Item {
    id: root
    width: parent ? parent.width : 400
    height: column.implicitHeight

    function show(text, actionText, onAction) {
        toasts.append({ text: text, actionText: actionText || "", key: Date.now() + Math.random() })
        if (onAction)
            actions[toasts.get(toasts.count - 1).key] = onAction
    }
    property var actions: ({})
    /** Toasts currently shown. */
    readonly property alias count: toasts.count

    ListModel { id: toasts }

    Column {
        id: column
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        spacing: Theme.spacing.s
        Repeater {
            model: toasts
            delegate: Rectangle {
                id: toast
                required property int index
                required property string text
                required property string actionText
                required property real key
                width: Math.min(520, label.implicitWidth + action.width + Theme.spacing.l * 3)
                height: 44
                radius: Theme.radius.m
                color: Theme.textPrimary
                anchors.horizontalCenter: parent ? parent.horizontalCenter : undefined
                Accessible.role: Accessible.AlertMessage
                Accessible.name: text

                Text {
                    textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
                    id: label
                    anchors.left: parent.left
                    anchors.leftMargin: Theme.spacing.l
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.min(implicitWidth, 420)
                    elide: Text.ElideRight
                    text: toast.text
                    color: Theme.background
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.font.body
                }
                Button {
                    id: action
                    visible: toast.actionText !== ""
                    width: visible ? implicitWidth : 0
                    anchors.right: parent.right
                    anchors.rightMargin: Theme.spacing.s
                    anchors.verticalCenter: parent.verticalCenter
                    variant: "text"
                    text: toast.actionText
                    onClicked: {
                        const cb = root.actions[toast.key]
                        if (cb) cb()
                        timer.triggered()
                    }
                }
                Timer {
                    id: timer
                    interval: 4000
                    running: true
                    onTriggered: {
                        delete root.actions[toast.key]
                        for (let i = 0; i < toasts.count; ++i) {
                            if (toasts.get(i).key === toast.key) { toasts.remove(i); break }
                        }
                    }
                }
            }
        }
    }
}
