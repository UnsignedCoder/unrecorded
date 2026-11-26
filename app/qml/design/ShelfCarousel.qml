import QtQuick
import YtmDesktop

// A titled horizontal row of cards with scroll buttons (home/explore/artist shelves).
// `shelf` is a shelf map (title, strapline, moreBrowseId, cards[]).
Column {
    id: root
    property var shelf: ({})
    property real artSize: 168
    signal cardOpened(var card)
    signal cardMenu(var card, real x, real y)
    signal moreClicked(string browseId)

    spacing: Theme.spacing.m
    width: parent ? parent.width : 800

    Item {
        width: root.width
        height: header.implicitHeight
        Column {
            id: header
            Text {
                textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
                visible: (root.shelf.strapline || "") !== ""
                text: (root.shelf.strapline || "").toUpperCase()
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.font.caption
                font.letterSpacing: 1
            }
            Text {
                textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
                text: root.shelf.title || ""
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.font.headline
                font.weight: Font.Bold
            }
        }
        Row {
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            spacing: Theme.spacing.xs
            Button {
                visible: (root.shelf.moreBrowseId || "") !== ""
                variant: "tonal"
                text: qsTr("More")
                onClicked: root.moreClicked(root.shelf.moreBrowseId)
            }
            IconButton {
                iconName: "chevron-left"
                toolTip: qsTr("Scroll left")
                enabled: !list.atXBeginning
                onClicked: list.flick(2400, 0)
            }
            IconButton {
                iconName: "chevron-right"
                toolTip: qsTr("Scroll right")
                enabled: !list.atXEnd
                onClicked: list.flick(-2400, 0)
            }
        }
    }

    ListView {
        id: list
        width: root.width
        height: root.artSize + 64
        orientation: ListView.Horizontal
        spacing: Theme.spacing.l
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        model: root.shelf.cards || []
        reuseItems: true
        delegate: Card {
            required property var modelData
            card: modelData
            artSize: root.artSize
            onOpened: (c) => root.cardOpened(c)
            onMenuRequested: (c, x, y) => root.cardMenu(c, x, y)
        }
    }
}
