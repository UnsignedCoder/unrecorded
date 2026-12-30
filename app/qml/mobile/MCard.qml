import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// A shelf card (14.5.4): 152 dp artwork (8 dp radius; round for artists), then two lines of
// text and a ⋮ button. One accessible node; long-press opens the same context sheet as ⋮.
T.AbstractButton {
    id: control
    property string title: ""
    property string subtitle: ""
    property string kindLabel: ""
    property string artworkUrl: ""
    property color artworkTint: Theme.surfaceRaised
    property bool round: false
    property real artSize: MTokens.cardArtwork
    property bool showMore: true
    /** Play, Open and More options without gestures (ADR-0283). */
    property var a11yActions: [
        { name: qsTr("Open"), run: () => control.clicked() },
        { name: qsTr("Play"), run: () => control.playRequested() },
        { name: qsTr("More options"), run: () => control.moreRequested(control) }
    ]

    signal moreRequested(Item anchor)
    signal playRequested()

    implicitWidth: artSize
    implicitHeight: art.height + MTokens.space.s + textBlock.implicitHeight
    focusPolicy: Qt.StrongFocus
    Accessible.role: Accessible.Button
    Accessible.name: (kindLabel !== "" ? kindLabel + ", " : "") + title + (subtitle !== "" ? ", " + subtitle : "")
    Accessible.onPressAction: control.clicked()
    onPressAndHold: {
        MobilePlatform.haptic("longPress")
        moreRequested(control)
    }

    contentItem: Item {
        MArtwork {
            id: art
            width: control.artSize
            height: control.artSize
            url: control.artworkUrl
            identity: control.title
            round: control.round
            tint: control.artworkTint
            iconName: control.round ? "person" : "album"
            radius: MTokens.radius.s
            scale: control.pressed ? MTokens.pressedScale : 1
            Behavior on scale { NumberAnimation { duration: Theme.motion.fast; easing.type: Easing.OutCubic } }
        }
        Item {
            id: textBlock
            anchors.top: art.bottom
            anchors.topMargin: MTokens.space.s
            width: control.artSize
            implicitHeight: Math.max(texts.implicitHeight, control.showMore ? MTokens.touchTarget : 0)
            Column {
                id: texts
                anchors.left: parent.left
                anchors.right: more.visible ? more.left : parent.right
                MText {
                    width: parent.width
                    role: "titleSmall"
                    font.pixelSize: MTokens.fontSize("body")
                    lineHeight: MTokens.lineHeight("body")
                    horizontalAlignment: control.round ? Text.AlignHCenter : Text.AlignLeft
                    text: control.title
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                }
                MText {
                    width: parent.width
                    visible: control.subtitle !== ""
                    role: "caption"
                    secondary: true
                    horizontalAlignment: control.round ? Text.AlignHCenter : Text.AlignLeft
                    text: control.subtitle
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                }
            }
            MIconButton {
                id: more
                objectName: "cardMoreButton"
                visible: control.showMore && !control.round
                anchors.right: parent.right
                anchors.rightMargin: -MTokens.space.m
                anchors.top: parent.top
                anchors.topMargin: -MTokens.space.s
                iconName: "more"
                iconSize: MTokens.iconSmall
                iconColor: Theme.textSecondary
                text: qsTr("More options for %1").arg(control.title)
                onClicked: control.moreRequested(more)
            }
        }
    }
    background: Item {
        FocusRing { x: -2; y: -2; width: art.width + 4; height: art.height + 4; anchors.fill: undefined; shown: control.visualFocus }
    }
}
