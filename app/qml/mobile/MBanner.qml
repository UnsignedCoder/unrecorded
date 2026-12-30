import QtQuick
import YtmDesktop

// A status banner (14.6.8, the desktop's 7.14 Banner on the phone): a thin strip under the top
// app bar that never covers content: it pushes the page down. Offline, the fallback player and
// "update available" use it. The text wraps (200 % font) instead of clipping; an optional action
// and a close button sit at the end, each a 48 dp target. Announced as a status, not an alert:
// it describes a state, it doesn't interrupt.
Rectangle {
    id: banner
    property string iconName: "offline"
    property string text: ""
    /** Optional action label ("View release"); empty hides the button. */
    property string actionText: ""
    /** Shows the close button. */
    property bool dismissible: false
    /** Shown or not; the strip animates its height unless motion is off. */
    property bool shown: false
    property real sideMargin: 16

    signal actionClicked()
    signal dismissed()

    width: parent ? parent.width : 360
    implicitHeight: shown ? Math.max(MTokens.touchTarget, body.implicitHeight + 2 * MTokens.space.xs) : 0
    height: implicitHeight
    visible: height > 0
    clip: true
    color: Theme.surfaceRaised
    Behavior on implicitHeight { NumberAnimation { duration: Theme.motion.fast; easing.type: Easing.BezierSpline; easing.bezierCurve: MTokens.standard } }
    Accessible.role: Accessible.StatusBar
    Accessible.name: text
    Accessible.ignored: !shown

    Item {
        id: body
        x: banner.sideMargin
        width: banner.width - banner.sideMargin - (banner.dismissible || banner.actionText !== "" ? MTokens.space.xs : banner.sideMargin)
        implicitHeight: Math.max(label.implicitHeight + 2 * MTokens.space.s, ends.implicitHeight)
        height: implicitHeight
        anchors.bottom: parent.bottom
        Icon {
            id: icon
            anchors.verticalCenter: parent.verticalCenter
            name: banner.iconName
            size: MTokens.iconSmall
            color: Theme.textSecondary
        }
        MText {
            id: label
            objectName: "bannerText"
            anchors.left: icon.right
            anchors.leftMargin: MTokens.space.m
            anchors.right: ends.left
            anchors.rightMargin: MTokens.space.s
            anchors.verticalCenter: parent.verticalCenter
            role: "body"
            text: banner.text
            wrapMode: Text.Wrap
            elide: Text.ElideNone
        }
        Row {
            id: ends
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            MButton {
                objectName: "bannerAction"
                visible: banner.actionText !== ""
                anchors.verticalCenter: parent.verticalCenter
                variant: "text"
                text: banner.actionText
                onClicked: banner.actionClicked()
            }
            MIconButton {
                objectName: "bannerClose"
                visible: banner.dismissible
                iconName: "close"
                iconColor: Theme.textSecondary
                text: qsTr("Dismiss")
                onClicked: banner.dismissed()
            }
        }
    }
    Rectangle {
        anchors.bottom: parent.bottom
        width: parent.width
        height: 1
        color: Theme.divider
    }
}
