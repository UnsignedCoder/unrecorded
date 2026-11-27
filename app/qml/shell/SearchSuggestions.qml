import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// The search box's dropdown (7.9.1): recent searches (local, removable, clearable), network
// suggestions (debounced and cached by SearchSuggestionsModel) and instant library matches.
// It never takes focus: typing stays in the field, Up/Down move the highlight (move()),
// Enter picks it (activateHighlighted()), a click picks directly.
T.Popup {
    id: popup
    required property Item field
    required property var suggestModel
    /** A text was chosen (recent or suggestion): search for it. */
    signal picked(string text)

    property int highlight: -1
    property bool dismissed: false
    /** The field is filtering a page (playlist search, ADR-0038): no dropdown, no suggestion requests. */
    property bool suppressed: false
    onSuppressedChanged: { if (!suppressed) suggestModel.query = field.text; refresh() }

    readonly property bool typing: suggestModel.query.trim() !== ""
    // Flat list: [{group, kind: "recent" | "suggestion" | "library", text, track}].
    readonly property var entries: {
        const out = []
        const recent = suggestModel.recent.slice(0, typing ? 3 : 8)
        for (const r of recent)
            out.push({ group: "recent", kind: "recent", text: r, track: null })
        if (typing) {
            for (const s of suggestModel.suggestions.slice(0, 8))
                out.push({ group: "suggestions", kind: "suggestion", text: s, track: null })
            for (const t of suggestModel.libraryMatches)
                out.push({ group: "library", kind: "library", text: t.title, track: t })
        }
        return out
    }
    onEntriesChanged: { highlight = -1; refresh() }

    function refresh() {
        const wanted = field.activeFocus && !dismissed && !suppressed && entries.length > 0
        if (wanted && !opened)
            open()
        else if (!wanted && opened)
            close()
    }
    function move(step) {
        if (!opened || entries.length === 0)
            return false
        highlight = (highlight + step + entries.length + 1) % (entries.length + 1)
        if (highlight === entries.length)
            highlight = -1 // past the end: back to what was typed
        if (highlight >= 0)
            list.positionViewAtIndex(highlight, ListView.Contain)
        return true
    }
    function activate(i) {
        const e = entries[i]
        if (!e)
            return
        dismissed = true
        close()
        if (e.kind === "library") {
            EngineBridge.playTracks([e.track], 0, qsTr("Your library"))
            return
        }
        popup.picked(e.text)
    }
    function activateHighlighted() {
        if (highlight < 0 || !opened)
            return false
        activate(highlight)
        return true
    }

    Connections {
        target: popup.field
        function onActiveFocusChanged() { if (popup.field.activeFocus) popup.dismissed = false; popup.refresh() }
        function onTextChanged() { if (!popup.suppressed) popup.suggestModel.query = popup.field.text }
        function onTextEdited() { popup.dismissed = false; popup.refresh() }
    }
    onClosed: if (field.activeFocus) dismissed = true // pressed outside: stay shut until the next keystroke

    parent: field
    x: 0
    y: field.height + Theme.spacing.s
    width: field.width
    height: Math.min(list.contentHeight, 440) + topPadding + bottomPadding
    padding: Theme.spacing.xs
    focus: false
    closePolicy: T.Popup.CloseOnPressOutsideParent

    background: Rectangle {
        radius: Theme.radius.m
        color: Theme.surfaceRaised
        border.color: Theme.divider
    }
    enter: Transition {
        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.fast; easing.type: Easing.OutCubic }
        NumberAnimation { property: "y"; from: popup.y - 6; to: popup.y; duration: Theme.motion.normal; easing.type: Easing.OutCubic }
    }
    exit: Transition { NumberAnimation { property: "opacity"; from: 1; to: 0; duration: Theme.motion.fast } }

    contentItem: ListView {
        id: list
        clip: true
        interactive: contentHeight > height
        boundsBehavior: Flickable.StopAtBounds
        model: popup.entries
        currentIndex: popup.highlight
        // Group headers live in the delegate: a JS-array model has no roles for `section`.
        delegate: Column {
            id: cell
            required property var modelData
            required property int index
            readonly property bool firstOfGroup: index === 0 || popup.entries[index - 1].group !== modelData.group
            width: ListView.view.width

            Item {
                visible: cell.firstOfGroup && (cell.modelData.group !== "suggestions" || cell.index > 0)
                width: parent.width
                height: cell.modelData.group === "suggestions" ? 9 : 32
                Rectangle {
                    visible: cell.modelData.group === "suggestions"
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width
                    height: 1
                    color: Theme.divider
                }
                Label {
                    visible: cell.modelData.group !== "suggestions"
                    x: Theme.spacing.m
                    anchors.verticalCenter: parent.verticalCenter
                    role: "caption"
                    secondary: true
                    text: cell.modelData.group === "recent" ? qsTr("Recent searches") : qsTr("In your library")
                }
                Button {
                    visible: cell.modelData.group === "recent" && !popup.typing
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    implicitHeight: 28
                    variant: "text"
                    text: qsTr("Clear")
                    focusPolicy: Qt.NoFocus
                    Accessible.name: qsTr("Clear recent searches")
                    onClicked: popup.suggestModel.clearRecent()
                }
            }
            Rectangle {
                id: entry
                readonly property var modelData: cell.modelData
                readonly property int index: cell.index
                width: parent.width
                height: modelData.kind === "library" ? 52 : 40
                radius: Theme.radius.s
                color: popup.highlight === index ? Theme.pressed : hover.hovered ? Theme.hover : "transparent"
                Accessible.role: Accessible.ListItem
                Accessible.name: modelData.kind === "library" ? qsTr("Play %1 from your library").arg(modelData.text) : modelData.text
    
                HoverHandler { id: hover }
                TapHandler { onTapped: popup.activate(entry.index) }
    
                Row {
                    x: Theme.spacing.m
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width - x - (removeButton.visible ? removeButton.width + Theme.spacing.xs : Theme.spacing.m)
                    spacing: Theme.spacing.m
                    Icon {
                        visible: entry.modelData.kind !== "library"
                        anchors.verticalCenter: parent.verticalCenter
                        name: entry.modelData.kind === "recent" ? "history" : "search"
                        size: 18
                        color: Theme.textSecondary
                    }
                    Artwork {
                        visible: entry.modelData.kind === "library"
                        anchors.verticalCenter: parent.verticalCenter
                        width: 40
                        height: 40
                        url: entry.modelData.track ? (entry.modelData.track.thumbnail || "") : ""
                        sizePx: 120
                        radius: Theme.radius.s
                    }
                    Column {
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width - 40 - Theme.spacing.m
                        Label {
                            width: parent.width
                            text: entry.modelData.text
                        }
                        Label {
                            visible: entry.modelData.kind === "library"
                            width: parent.width
                            role: "caption"
                            secondary: true
                            text: entry.modelData.track ? qsTr("Song • %1").arg(entry.modelData.track.artistsText || "") : ""
                        }
                    }
                }
                IconButton {
                    id: removeButton
                    visible: entry.modelData.kind === "recent"
                    anchors.right: parent.right
                    anchors.rightMargin: Theme.spacing.xs
                    anchors.verticalCenter: parent.verticalCenter
                    width: 28
                    height: 28
                    iconSize: 14
                    iconName: "close"
                    focusPolicy: Qt.NoFocus
                    toolTip: qsTr("Remove from recent searches")
                    onClicked: popup.suggestModel.removeRecent(entry.modelData.text)
                }
            }
        }
    }
}
