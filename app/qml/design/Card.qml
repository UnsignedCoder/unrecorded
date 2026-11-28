import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// A tile in a shelf or grid: artwork + title + subtitle (album, playlist, artist, mood).
// `card` is a card map from the models (Convert::ToVariant(Card)). Emits `opened(card)` on
// click/Enter and `menuRequested(card, x, y)` on right-click / Menu key, then (unless `autoMenu`
// is false) opens the shared CardMenu or TrackMenu through ItemMenus (7.11).
T.ItemDelegate {
    id: control
    property var card: ({})
    property real artSize: 168
    /** Open the shared menu (ItemMenus) on menu requests; false = the page handles menuRequested itself. */
    property bool autoMenu: true
    signal opened(var card)
    signal menuRequested(var card, real x, real y)

    readonly property bool isArtist: card.kind === "artist"

    /** Emits menuRequested and opens the shared menu there (x, y in this card's coordinates). */
    function openMenu(x, y) {
        menuRequested(card, x, y)
        if (autoMenu)
            ItemMenus.openCard(card, control, x, y)
    }
    implicitWidth: artSize
    implicitHeight: artSize + Theme.spacing.s + titleText.implicitHeight + subtitleText.implicitHeight
    focusPolicy: rovingFocus ? Qt.ClickFocus : Qt.StrongFocus
    /**
     * Inside a ListView/GridView that is itself the Tab stop and moves with the arrow keys
     * (9.8): the row/card then takes focus only by click or from the view. Elsewhere (rows in
     * a Repeater) it is its own Tab stop and the arrow keys step to the previous/next one.
     */
    property bool rovingFocus: false
    /** Moves keyboard focus to the previous/next item in the Tab chain. */
    function stepFocus(forward) {
        const next = nextItemInFocusChain(forward)
        if (next && next !== control)
            next.forceActiveFocus(forward ? Qt.TabFocusReason : Qt.BacktabFocusReason)
    }
    Keys.onLeftPressed: (event) => { if (rovingFocus) { event.accepted = false; return } stepFocus(false) }
    Keys.onRightPressed: (event) => { if (rovingFocus) { event.accepted = false; return } stepFocus(true) }
    // Enter/Return activate like Space (Qt Quick only maps Space on Windows), plan 9.8.
    Keys.onReturnPressed: (event) => { control.click(); event.accepted = true }
    Keys.onEnterPressed: (event) => { control.click(); event.accepted = true }
    Accessible.name: (card.title || "") + (card.subtitle ? ", " + card.subtitle : "")
    onClicked: opened(card)
    Keys.onMenuPressed: openMenu(width / 2, height / 2)
    Keys.onPressed: (event) => {
        if (event.key === Qt.Key_F10 && (event.modifiers & Qt.ShiftModifier)) {
            openMenu(width / 2, height / 2)
            event.accepted = true
        }
    }
    Accessible.role: Accessible.ListItem
    Accessible.description: qsTr("Enter opens. Menu key or Shift+F10 for more actions.")

    contentItem: Column {
        spacing: 2
        Artwork {
            width: control.artSize
            height: control.artSize
            url: control.card.thumbnail || ""
            // The card's target: new artwork for the same card keeps the old image until it loads (ADR-0188).
            identity: (control.card.kind || "") + ":" + (control.card.browseId || control.card.playlistId || control.card.videoId || control.card.title || "")
            round: control.isArtist
            scale: control.hovered ? 1.02 : 1.0
            Behavior on scale { NumberAnimation { duration: Theme.motion.normal; easing.type: Easing.OutCubic } }
            // "More" button over the artwork (7.11), shown on hover or keyboard focus.
            Rectangle {
                anchors.top: parent.top
                anchors.right: parent.right
                anchors.margins: Theme.spacing.xs
                width: 36
                height: 36
                radius: width / 2
                color: Theme.overlay
                visible: control.hovered || (control.activeFocus && A11y.keyboardNavigation) || moreButton.hovered
                IconButton {
                    id: moreButton
                    anchors.centerIn: parent
                    width: 32
                    height: 32
                    iconSize: 18
                    iconName: "more"
                    toolTip: qsTr("More actions")
                    focusPolicy: Qt.NoFocus // the card is the tab stop; Menu key or Shift+F10 (9.8)
                    onClicked: {
                        const p = mapToItem(control, width / 2, height)
                        control.openMenu(p.x, p.y)
                    }
                }
            }
        }
        Item { width: 1; height: Theme.spacing.s - 2 }
        Text {
            textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
            id: titleText
            width: control.artSize
            text: control.card.title || ""
            elide: Text.ElideRight
            horizontalAlignment: control.isArtist ? Text.AlignHCenter : Text.AlignLeft
            color: Theme.textPrimary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.font.body
            font.weight: Font.DemiBold
        }
        Text {
            textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
            id: subtitleText
            width: control.artSize
            text: control.card.subtitle || ""
            elide: Text.ElideRight
            maximumLineCount: 2
            wrapMode: Text.Wrap
            horizontalAlignment: titleText.horizontalAlignment
            color: Theme.textSecondary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.font.caption
        }
    }
    background: FocusRing { shown: control.activeFocus }

    TapHandler {
        acceptedButtons: Qt.RightButton
        onTapped: (point) => control.openMenu(point.position.x, point.position.y)
    }
}
