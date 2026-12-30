import QtQuick
import YtmDesktop

// A settings section header: accent-coloured label, a heading for TalkBack.
MText {
    property real sideMargin: 16
    leftPadding: sideMargin
    rightPadding: sideMargin
    topPadding: MTokens.space.l
    width: parent ? parent.width : implicitWidth
    height: Math.max(MTokens.touchTarget, implicitHeight)
    role: "label"
    color: Theme.accent
    wrapMode: Text.Wrap
    Accessible.role: Accessible.Heading
    Accessible.name: text
    Accessible.ignored: false
}
