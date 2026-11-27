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
                focusPolicy: Qt.NoFocus // keyboard users move inside the shelf with the arrows
                iconName: "chevron-left"
                toolTip: qsTr("Scroll left")
                enabled: !list.atXBeginning
                onClicked: list.flick(2400, 0)
            }
            IconButton {
                focusPolicy: Qt.NoFocus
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
        // One Tab stop per shelf; Left/Right/Home/End move inside it (9.8).
        activeFocusOnTab: true
        keyNavigationEnabled: true
        Keys.onPressed: (event) => {
            if (event.key === Qt.Key_Home && count > 0) { currentIndex = 0; event.accepted = true }
            else if (event.key === Qt.Key_End && count > 0) { currentIndex = count - 1; event.accepted = true }
        }
        Accessible.role: Accessible.List
        Accessible.name: root.shelf.title || ""
        delegate: Card {
            required property var modelData
            required property int index
            rovingFocus: true
            focus: ListView.isCurrentItem
            onActiveFocusChanged: if (activeFocus) ListView.view.currentIndex = index
            card: modelData
            artSize: root.artSize
            onOpened: (c) => root.cardOpened(c)
            onMenuRequested: (c, x, y) => root.cardMenu(c, x, y)
        }
    }
}
