import QtQuick
import YtmDesktop

// Snackbars (14.5.4): one short message at a time above the mini player, with an optional
// action ("Undo"). show(text, actionText, onAction, timeoutMs): a newer one replaces the shown
// one (its action is dropped, not run). It stays 4 s, 5 s with an action (enough to reach Undo
// with a thumb); TalkBack users get 10 s. Announced as an alert. Inverse colours so it reads
// over any page.
Item {
    id: root
    /** The message shown, empty when none. */
    readonly property string text: current ? current.text : ""
    readonly property string actionText: current ? current.actionText : ""
    readonly property bool shown: current !== null
    property var current: null
    /** How long the shown one stays (ms). */
    readonly property int timeout: timer.interval

    function show(text, actionText, onAction, timeoutMs) {
        current = { text: String(text || ""), actionText: actionText || "", action: onAction || null }
        timer.interval = timeoutMs > 0 ? timeoutMs : (MobilePlatform.screenReaderActive ? 10000 : (onAction ? 5000 : 4000))
        timer.restart()
    }
    function hide() {
        timer.stop()
        current = null
    }
    /** The action button: runs the action once and hides. */
    function act() {
        const run = current ? current.action : null
        hide()
        if (run)
            run()
    }

    implicitHeight: plate.height
    height: implicitHeight

    Timer { id: timer; onTriggered: root.hide() }

    Rectangle {
        id: plate
        objectName: "snackbar"
        anchors.horizontalCenter: parent.horizontalCenter
        width: Math.min(root.width, MTokens.snackbarMaxWidth)
        height: Math.max(MTokens.touchTarget, Math.max(label.implicitHeight, action.implicitHeight) + 2 * MTokens.space.s)
        radius: MTokens.radius.xs
        color: Theme.textPrimary
        opacity: root.shown ? 1 : 0
        visible: opacity > 0
        y: root.shown ? 0 : MTokens.space.l
        Behavior on opacity { NumberAnimation { duration: Theme.motion.normal } }
        Behavior on y { NumberAnimation { duration: Theme.motion.normal; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.emphasizedDecelerate } }
        Accessible.role: Accessible.AlertMessage
        Accessible.name: root.text

        MText {
            id: label
            anchors.left: parent.left
            anchors.leftMargin: MTokens.space.l
            anchors.right: action.visible ? action.left : parent.right
            anchors.rightMargin: MTokens.space.s
            anchors.verticalCenter: parent.verticalCenter
            role: "body"
            color: Theme.background
            text: root.text
            wrapMode: Text.Wrap
            maximumLineCount: 3
        }
        MButton {
            id: action
            objectName: "snackbarAction"
            visible: root.actionText !== ""
            anchors.right: parent.right
            anchors.rightMargin: MTokens.space.xs
            anchors.verticalCenter: parent.verticalCenter
            variant: "text"
            text: root.actionText
            contentColor: Theme.background
            onClicked: root.act()
        }
    }
}
