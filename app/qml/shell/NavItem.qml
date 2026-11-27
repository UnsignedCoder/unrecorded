import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// One sidebar entry: an icon (or a playlist's artwork), label, optional second line;
// highlighted when selected. In the compact sidebar (ADR-0152) only the icon shows: the label
// fades out while the sidebar narrows (the icon never moves), and hovering shows the label as
// a tooltip to the right. The accessible name is the label in both modes.
T.ItemDelegate {
    id: control
    property string iconName: ""
    /** Artwork URL shown instead of an icon (playlists). */
    property string thumbnail: ""
    property string secondaryText: ""
    property bool selected: false
    /** Icon-only mode: labels hidden, tooltip on hover. */
    property bool compact: false
    /** The width the label column has in the full sidebar (kept while narrowing: the edge clips it). */
    property real expandedLabelWidth: 240 - 2 * Theme.spacing.s - leftPadding - rightPadding - glyphSize - Theme.spacing.m

    readonly property bool hasGlyph: iconName !== "" || thumbnail !== "" || compact
    readonly property real glyphSize: thumbnail !== "" || (compact && iconName === "") ? 32 : 22

    implicitHeight: secondaryText !== "" && !compact ? 52 : 44
    Behavior on implicitHeight { NumberAnimation { duration: Theme.motion.panel; easing.type: Easing.OutCubic } }
    // A fixed left inset: the icon stays put while the sidebar animates between its two widths.
    leftPadding: thumbnail !== "" || (compact && iconName === "") ? 12 : 17
    rightPadding: Theme.spacing.m
    clip: true
    focusPolicy: rovingFocus ? Qt.ClickFocus : Qt.StrongFocus
    /** Inside the playlists ListView, which is the Tab stop and moves with Up/Down (9.8). */
    property bool rovingFocus: false
    /** Up/Down step through the sidebar's entries (the focus chain) when not roving. */
    function stepFocus(forward) {
        const next = nextItemInFocusChain(forward)
        if (next && next !== control)
            next.forceActiveFocus(forward ? Qt.TabFocusReason : Qt.BacktabFocusReason)
    }
    Keys.onUpPressed: (event) => { if (rovingFocus) { event.accepted = false; return } stepFocus(false) }
    Keys.onDownPressed: (event) => { if (rovingFocus) { event.accepted = false; return } stepFocus(true) }
    // Enter/Return activate like Space (Qt Quick only maps Space on Windows), plan 9.8.
    Keys.onReturnPressed: (event) => { control.click(); event.accepted = true }
    Keys.onEnterPressed: (event) => { control.click(); event.accepted = true }
    Accessible.name: text
    Accessible.description: secondaryText
    Accessible.role: Accessible.PageTab
    Accessible.selected: selected

    contentItem: Item {
        implicitHeight: Math.max(glyph.height, texts.implicitHeight)
        Item {
            id: glyph
            width: control.glyphSize
            height: control.glyphSize
            anchors.verticalCenter: parent.verticalCenter
            visible: control.hasGlyph
            Icon {
                anchors.centerIn: parent
                visible: control.iconName !== ""
                name: control.iconName
                size: 22
                color: control.selected ? Theme.textPrimary : Theme.textSecondary
                Behavior on color { ColorAnimation { duration: Theme.motion.fast } }
            }
            Artwork {
                anchors.fill: parent
                visible: control.iconName === "" && control.thumbnail !== ""
                url: control.thumbnail
                sizePx: 64
                radius: Theme.radius.s
            }
            // A playlist without artwork: its initial on a tile (compact mode needs something to show).
            Rectangle {
                anchors.fill: parent
                visible: control.iconName === "" && control.thumbnail === ""
                radius: Theme.radius.s
                color: Theme.surfaceRaised
                Text {
                    textFormat: Text.PlainText // untrusted strings: never rich text
                    anchors.centerIn: parent
                    text: control.text.length > 0 ? control.text.charAt(0).toUpperCase() : ""
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.font.title
                    font.weight: Font.DemiBold
                }
            }
        }
        Column {
            id: texts
            x: control.hasGlyph ? glyph.width + Theme.spacing.m : 0
            anchors.verticalCenter: parent.verticalCenter
            width: Math.max(control.availableWidth - x, control.expandedLabelWidth)
            opacity: control.compact ? 0 : 1
            visible: opacity > 0
            Behavior on opacity { NumberAnimation { duration: Theme.motion.fast; easing.type: Easing.OutCubic } }
            Label {
                width: control.compact ? parent.width : control.availableWidth - texts.x
                text: control.text
                role: control.iconName !== "" ? "title" : "body"
                color: control.selected ? Theme.textPrimary : Theme.textSecondary
            }
            Label {
                width: control.compact ? parent.width : control.availableWidth - texts.x
                visible: control.secondaryText !== ""
                text: control.secondaryText
                role: "caption"
                secondary: true
            }
        }
    }
    background: Rectangle {
        radius: Theme.radius.m
        color: control.selected ? Theme.pressed : control.hovered ? Theme.hover : "transparent"
        Behavior on color { ColorAnimation { duration: Theme.motion.fast } }
        FocusRing { shown: control.activeFocus; radius: Theme.radius.m + 2; anchors.margins: 0 }
    }

    // Compact mode: the label to the right, after a short delay (no delay for keyboard focus).
    ToolTip {
        text: control.text
        visible: control.compact && (control.hovered || (control.activeFocus && A11y.keyboardNavigation))
        delay: control.activeFocus && !control.hovered ? 0 : 300
        x: control.width + Theme.spacing.s
        y: (control.height - implicitHeight) / 2
    }
}
