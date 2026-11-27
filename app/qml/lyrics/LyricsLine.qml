pragma ComponentBehavior: Bound
import QtQuick
import YtmDesktop

// One lyric line (8.4.2, 8.4.5): a delegate of LyricsView's ListView, built once per row and
// never per frame. The words are laid out by a Flow, each word a dim base text plus a bright
// copy clipped to the wipe. Only the active line reads the per-frame fill, and inside it only
// the word the wipe is in (LyricsModel.fillWord has its own signal), so a frame costs one
// binding and one clip width.
//
// Lyrics text is untrusted: plain text only, everywhere.
Item {
    id: line
    required property int index
    required property string text
    required property var words
    required property bool verseStart
    required property bool selected
    /** Share mode: the line can be picked next without leaving a gap (LyricsModel, ADR-0180). */
    required property bool selectable

    /** The LyricsModel (the view sets it). */
    property var lyrics: null
    /** Font size in px. */
    property real fontPx: Theme.font.display
    /** Share selection mode: no seeking, selection highlight. */
    property bool selecting: false
    /** The document is synced (otherwise a plain list with no highlighting). */
    property bool synced: lyrics ? lyrics.synced : false
    /** Space between rows (the selection highlight closes it, so a selected run reads as one block). */
    property real rowGap: 0
    /** Scale of the active line. */
    property real activeScale: 1.05

    signal seekRequested(int row)
    /** Share mode: Enter on the focused line picks it (Shift+Enter fills up to it), like a click. */
    signal selectRequested(int row, bool extend)

    readonly property bool isActive: synced && lyrics !== null && lyrics.lineIndex === index
    readonly property bool isPast: synced && lyrics !== null && lyrics.lineIndex > index
    readonly property bool showGap: synced && lyrics !== null && lyrics.inGap && lyrics.lineIndex + 1 === index
    /** Width of a space at fontPx (the view measures it once for every row). */
    property real spaceWidth: fontPx * 0.25
    /** Opacity of the unfilled text: active (unfilled part), past dimmed, upcoming muted. */
    // In share mode, lines that can't join the block (they would leave a gap) are dimmed further.
    readonly property real baseOpacity: selecting ? (selected ? 1.0 : selectable ? 0.45 : 0.2)
                                      : !synced ? 0.92
                                      : isActive ? 0.42
                                      : isPast ? 0.32
                                      : 0.58

    // Animated per line, read by every word: one Behavior per row instead of one per word.
    property real shownOpacity: hover.hovered && !selecting && synced ? Math.min(1, baseOpacity + 0.25) : baseOpacity
    Behavior on shownOpacity { NumberAnimation { duration: Theme.motion.normal } }
    property real wipeOpacity: isActive && !selecting ? 1 : 0
    Behavior on wipeOpacity { NumberAnimation { duration: Theme.motion.normal } }

    width: ListView.view ? ListView.view.width : implicitWidth
    implicitHeight: column.y + column.height
    Accessible.role: synced ? Accessible.ListItem : Accessible.StaticText
    Accessible.name: text
    Accessible.description: selecting ? (selected ? qsTr("Selected") : selectable ? qsTr("Enter selects") : qsTr("Not next to the selection"))
                            : synced ? qsTr("Enter jumps here") : ""
    // Keyboard (9.8): the lyrics list is one Tab stop, Up/Down pick a line, Enter seeks to it.
    focus: ListView.isCurrentItem
    Keys.onReturnPressed: (event) => line.activate((event.modifiers & Qt.ShiftModifier) !== 0)
    Keys.onEnterPressed: (event) => line.activate((event.modifiers & Qt.ShiftModifier) !== 0)
    /** Enter: picks the line in share mode, seeks to it otherwise. */
    function activate(extend) {
        if (selecting)
            selectRequested(index, extend)
        else if (synced)
            seekRequested(index)
    }
    FocusRing { shown: line.activeFocus; radius: Theme.radius.s }

    // Selection highlight (share mode).
    Rectangle {
        anchors.fill: column
        anchors.leftMargin: -Theme.spacing.s
        anchors.rightMargin: -Theme.spacing.s
        anchors.topMargin: -line.rowGap / 2
        anchors.bottomMargin: -line.rowGap / 2
        radius: Theme.radius.s
        color: Theme.accent
        opacity: line.selecting && line.selected ? 0.16 : 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: Theme.motion.fast } }
    }

    Column {
        id: column
        y: line.verseStart ? Theme.spacing.xl : 0
        width: parent.width
        spacing: Theme.spacing.s

        // Instrumental gap before this line: three dots filling with the gap.
        Item {
            width: parent.width
            height: line.showGap ? gapLoader.implicitHeight + Theme.spacing.s : 0
            visible: height > 0
            clip: true
            Behavior on height { NumberAnimation { duration: Theme.motion.normal; easing.type: Easing.OutCubic } }
            Loader {
                id: gapLoader
                active: line.showGap
                sourceComponent: GapDots {
                    dotSize: Math.max(8, line.fontPx * 0.32)
                    progress: line.lyrics ? line.lyrics.gapProgress : 0
                }
            }
        }

        Flow {
            id: flow
            // Laid out at the width it has when scaled up, so activating a line never reflows it.
            width: parent.width / line.activeScale
            transformOrigin: Item.Left
            scale: line.isActive ? line.activeScale : 1.0
            Behavior on scale { NumberAnimation { duration: Theme.motion.normal; easing.type: Easing.OutCubic } }

            Repeater {
                model: line.words
                delegate: Item {
                    id: word
                    required property var modelData
                    required property int index
                    readonly property string label: modelData.text
                    // Past lines stay "filled" so the bright layer fades out instead of snapping off.
                    readonly property real fill: line.isActive
                        ? (index < line.lyrics.fillWord ? 1 : index > line.lyrics.fillWord ? 0 : line.lyrics.fillProgress)
                        : (line.isPast ? 1 : 0)
                    implicitWidth: base.implicitWidth + (/\s$/.test(label) ? line.spaceWidth : 0)
                    implicitHeight: base.implicitHeight
                    width: implicitWidth
                    height: implicitHeight

                    Text {
                        id: base
                        textFormat: Text.PlainText
                        text: word.label.trim()
                        color: Theme.textPrimary
                        opacity: line.shownOpacity
                        font.family: Theme.fontFamily
                        font.pixelSize: line.fontPx
                        font.weight: Font.Bold
                    }
                    // The bright copy, clipped to the wipe. Its text is set only while it can show,
                    // so rows that never play never lay it out.
                    Text {
                        width: base.width * word.fill
                        clip: true
                        textFormat: Text.PlainText
                        text: line.wipeOpacity > 0 && word.fill > 0 ? base.text : ""
                        color: Theme.textPrimary
                        opacity: line.wipeOpacity
                        visible: text !== ""
                        font.family: Theme.fontFamily
                        font.pixelSize: line.fontPx
                        font.weight: Font.Bold
                    }
                }
            }
        }
    }

    HoverHandler {
        id: hover
        enabled: line.synced && !line.selecting
        cursorShape: Qt.PointingHandCursor
    }
    TapHandler {
        enabled: line.synced && !line.selecting
        onTapped: line.seekRequested(line.index)
    }
}
