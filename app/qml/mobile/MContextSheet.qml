import QtQuick
import YtmDesktop

// Every context menu on the phone is this sheet (14.5.4, MOBILE_UX.md "Long-press menus are
// sheets"). The actions are the desktop's own menus (TrackMenu, CardMenu: one action list for
// both UIs), read as data instead of shown as a popup: each shown MenuItem becomes a 56 dp row
// with its icon; destructive entries go last in the danger colour; choosing one closes the sheet
// first, then triggers the entry. The header shows the item's artwork, title and subtitle.
MBottomSheet {
    id: sheet
    /** The menu whose entries are listed (a design/ContextMenu: TrackMenu, CardMenu, ...). */
    property var menu: null
    property string headerTitle: ""
    property string headerSubtitle: ""
    property string headerArtwork: ""
    property bool headerRound: false
    /** The rows, rebuilt on open: [{text, iconName, enabled, destructive, item}]. */
    property var entries: []

    title: headerTitle

    /** Reads the menu's shown entries (MenuItem.shown, not `visible`: the popup is never shown). */
    function collect(source) {
        const plain = []
        const danger = []
        if (!source)
            return plain
        for (let i = 0; i < source.count; ++i) {
            const item = source.itemAt(i)
            if (!item || item.shown === undefined || !item.shown || item.text === undefined)
                continue // separators and hidden entries
            const entry = { text: item.text, iconName: item.iconName || "", enabled: item.enabled, destructive: item.destructive === true, item: item }
            if (entry.destructive)
                danger.push(entry)
            else
                plain.push(entry)
        }
        return plain.concat(danger)
    }
    /** Opens for `source` (a menu already filled with its track or card) from `origin`. */
    function openFor(source, origin, header) {
        menu = source
        headerTitle = header && header.title || ""
        headerSubtitle = header && header.subtitle || ""
        headerArtwork = header && header.artwork || ""
        headerRound = header && header.round === true
        entries = collect(source)
        open(origin)
    }
    function choose(entry) {
        if (!entry.enabled)
            return
        dismiss()
        entry.item.triggered()
    }

    Item {
        width: parent.width
        height: Math.max(MTokens.rowTwoLine, headerTexts.implicitHeight + 2 * MTokens.space.s)
        visible: sheet.headerTitle !== ""
        Accessible.role: Accessible.StaticText
        Accessible.name: sheet.headerTitle + (sheet.headerSubtitle !== "" ? ", " + sheet.headerSubtitle : "")
        MArtwork {
            id: headerArt
            x: MTokens.space.l
            width: 56
            height: 56
            anchors.verticalCenter: parent.verticalCenter
            url: sheet.headerArtwork
            round: sheet.headerRound
            radius: MTokens.radius.xs
        }
        Column {
            id: headerTexts
            anchors.left: headerArt.right
            anchors.leftMargin: MTokens.space.l
            anchors.right: parent.right
            anchors.rightMargin: MTokens.space.l
            anchors.verticalCenter: parent.verticalCenter
            MText { width: parent.width; role: "titleSmall"; text: sheet.headerTitle; wrapMode: Text.Wrap; maximumLineCount: 2 }
            MText { width: parent.width; role: "body"; secondary: true; text: sheet.headerSubtitle; visible: text !== ""; wrapMode: Text.Wrap; maximumLineCount: 2 }
        }
    }
    Rectangle {
        width: parent.width
        height: 1
        color: Theme.divider
        visible: sheet.headerTitle !== ""
    }
    Repeater {
        model: sheet.entries
        delegate: MListRow {
            required property var modelData
            width: parent ? parent.width : 0
            size: "oneLine"
            leading: modelData.iconName !== "" ? "icon" : "none"
            iconName: modelData.iconName
            title: modelData.text
            destructive: modelData.destructive
            enabled: modelData.enabled
            dimmed: !modelData.enabled
            showMore: false
            onClicked: sheet.choose(modelData)
        }
    }
}
