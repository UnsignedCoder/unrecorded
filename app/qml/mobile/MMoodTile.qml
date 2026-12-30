import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// A mood or genre tile (Explore, inside Search): a 56 dp tile with a colour stripe on its leading
// edge, like the desktop's mood buttons. The label wraps instead of clipping at big font sizes.
T.AbstractButton {
    id: control
    property color stripe: Theme.accent

    implicitHeight: Math.max(56, label.implicitHeight + 2 * MTokens.space.m)
    focusPolicy: Qt.StrongFocus
    Accessible.role: Accessible.Button
    Accessible.name: text
    Accessible.onPressAction: control.clicked()

    background: Rectangle {
        radius: MTokens.radius.s
        color: Theme.surfaceRaised
        clip: true
        Rectangle { width: 6; height: parent.height; color: control.stripe; topLeftRadius: MTokens.radius.s; bottomLeftRadius: MTokens.radius.s }
        MStateLayer { radius: parent.radius; pressed: control.pressed }
        FocusRing { shown: control.visualFocus; radius: parent.radius + 3 }
    }
    contentItem: MText {
        id: label
        leftPadding: MTokens.space.l + 6
        rightPadding: MTokens.space.m
        role: "label"
        text: control.text
        wrapMode: Text.Wrap
        maximumLineCount: 2
    }
}
