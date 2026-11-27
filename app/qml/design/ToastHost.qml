pragma ComponentBehavior: Bound
import QtQuick
import YtmDesktop

// Bottom-centred stack of short, non-blocking messages (errors from commands, "Added to
// queue", ...). Call show(text[, actionText, onAction]). Each toast fades after 4 s.
// Motion (ADR-0150): a toast rises in and fades in, fades out when it expires, and the others
// slide to close the gap. Material (ADR-0151): the floating translucent surface with a shadow.
Item {
    id: root
    width: parent ? parent.width : 400
    height: stack.contentHeight

    function show(text, actionText, onAction) {
        toasts.append({ text: text, actionText: actionText || "", key: Date.now() + Math.random() })
        if (onAction)
            actions[toasts.get(toasts.count - 1).key] = onAction
    }
    property var actions: ({})
    /** Toasts currently shown. */
    readonly property alias count: toasts.count

    ListModel { id: toasts }

    // A ListView only for its add/remove/displaced transitions: never scrolls, takes no focus.
    ListView {
        id: stack
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        width: 560
        height: contentHeight
        interactive: false
        verticalLayoutDirection: ListView.BottomToTop
        spacing: Theme.spacing.s
        model: toasts
        add: Transition {
            NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.normal; easing.type: Easing.OutCubic }
            NumberAnimation { property: "scale"; from: 0.94; to: 1; duration: Theme.motion.normal; easing.type: Easing.OutBack }
        }
        remove: Transition {
            NumberAnimation { property: "opacity"; to: 0; duration: Theme.motion.normal }
        }
        displaced: Transition {
            NumberAnimation { property: "y"; duration: Theme.motion.normal; easing.type: Easing.OutCubic }
        }
        delegate: Item {
            id: toast
            required property int index
            required property string text
            required property string actionText
            required property real key
            width: stack.width
            height: 44
            Accessible.role: Accessible.AlertMessage
            Accessible.name: text

            Surface {
                id: plate
                anchors.horizontalCenter: parent.horizontalCenter
                width: Math.min(520, label.implicitWidth + action.width + Theme.spacing.l * 3)
                height: parent.height
                radius: Theme.radius.l
                elevated: true

                Text {
                    textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
                    id: label
                    anchors.left: parent.left
                    anchors.leftMargin: Theme.spacing.l
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.min(implicitWidth, 420)
                    elide: Text.ElideRight
                    text: toast.text
                    color: Theme.textPrimary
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
            }
            Timer {
                id: timer
                interval: 4000 // how long a message stays readable: a reading time, not an animation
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
