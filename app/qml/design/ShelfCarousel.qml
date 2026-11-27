import QtQuick
import YtmDesktop

// A titled horizontal row of cards with scroll buttons (home/explore/artist shelves).
// `shelf` is a shelf map (title, strapline, moreBrowseId, cards[]).
Column {
    id: root
    property var shelf: ({})
    /** Optional item model of the shelf's cards (ShelfPageModel `items`): refreshes animate instead of rebuilding. */
    property var items: null
    /** The cards ListView (tests read its transitions). */
    readonly property alias view: list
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
        // A shelf page's item model (rows {key, entry}) diffs a refresh in place (ADR-0180);
        // pages without one pass the plain array.
        model: root.items !== null ? root.items : (root.shelf.cards || [])
        reuseItems: true
        // A refresh: new cards fade and grow in, gone ones fade out, the rest slide over.
        add: Transition {
            objectName: "carouselAdd"
            NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.list; easing.type: Easing.OutCubic }
            NumberAnimation { property: "scale"; from: 0.94; to: 1; duration: Theme.motion.list; easing.type: Easing.OutCubic }
        }
        remove: Transition {
            NumberAnimation { property: "opacity"; to: 0; duration: Theme.motion.list }
            NumberAnimation { property: "scale"; to: 0.94; duration: Theme.motion.list }
        }
        displaced: Transition {
            NumberAnimation { property: "x"; duration: Theme.motion.list; easing.type: Easing.OutCubic }
            // An interrupted add/remove never leaves a card half-faded.
            NumberAnimation { properties: "opacity,scale"; to: 1; duration: Theme.motion.list }
        }
        move: Transition {
            NumberAnimation { property: "x"; duration: Theme.motion.list; easing.type: Easing.OutCubic }
            NumberAnimation { properties: "opacity,scale"; to: 1; duration: Theme.motion.list }
        }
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
            required property var model
            required property int index
            rovingFocus: true
            focus: ListView.isCurrentItem
            onActiveFocusChanged: if (activeFocus) ListView.view.currentIndex = index
            // An item model row carries the card as `entry`; an array row is the card itself.
            card: model.entry !== undefined ? model.entry : model.modelData
            artSize: root.artSize
            onOpened: (c) => root.cardOpened(c)
            onMenuRequested: (c, x, y) => root.cardMenu(c, x, y)
        }
    }
}
