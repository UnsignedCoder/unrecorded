import QtQuick
import YtmDesktop

// A horizontal shelf (14.5.2 placeholder content; the real shelves land in 14.6): a header with
// an optional "More" button, then a row of MCards that scrolls sideways and starts at the screen
// margin. Its header is a heading for TalkBack's heading navigation.
Column {
    id: shelf
    property string title: ""
    /** [{title, subtitle, tint, thumbnail}] */
    property var items: []
    property bool round: false
    property real sideMargin: 16
    property bool showMore: true
    /** The header button's label ("See all" on an artist's shelves). */
    property string moreText: qsTr("More")
    signal moreClicked()
    signal cardClicked(var card)
    signal cardMenu(var card, Item anchor)

    spacing: MTokens.space.s

    Item {
        width: shelf.width
        height: Math.max(MTokens.touchTarget, heading.implicitHeight)
        MText {
            id: heading
            anchors.left: parent.left
            anchors.leftMargin: shelf.sideMargin
            anchors.right: more.visible ? more.left : parent.right
            anchors.rightMargin: MTokens.space.s
            anchors.verticalCenter: parent.verticalCenter
            role: "title"
            text: shelf.title
            wrapMode: Text.Wrap
            maximumLineCount: 2
            Accessible.role: Accessible.Heading
            Accessible.name: text
            Accessible.ignored: false
        }
        MButton {
            id: more
            objectName: "shelfMore"
            visible: shelf.showMore
            anchors.right: parent.right
            anchors.rightMargin: shelf.sideMargin - MTokens.space.m
            anchors.verticalCenter: parent.verticalCenter
            variant: "text"
            text: shelf.moreText
            Accessible.name: qsTr("%1: %2").arg(shelf.moreText).arg(shelf.title)
            onClicked: shelf.moreClicked()
        }
    }
    ListView {
        id: cards
        width: shelf.width
        height: contentItem.childrenRect.height
        orientation: ListView.Horizontal
        leftMargin: shelf.sideMargin
        rightMargin: shelf.sideMargin
        spacing: MTokens.space.m
        clip: false
        boundsBehavior: Flickable.StopAtBounds
        model: shelf.items
        Accessible.role: Accessible.List
        Accessible.name: shelf.title
        delegate: MCard {
            required property var modelData
            title: modelData.title
            subtitle: modelData.subtitle || ""
            kindLabel: shelf.round ? qsTr("Artist") : ""
            artworkUrl: modelData.thumbnail || ""
            artworkTint: modelData.tint || Theme.surfaceRaised
            round: shelf.round
            onClicked: shelf.cardClicked(modelData)
            onMoreRequested: anchor => shelf.cardMenu(modelData, anchor)
        }
    }
}
