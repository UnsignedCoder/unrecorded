import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// The lyrics preview on Now Playing (14.6.5): a card under the controls showing the line being
// sung and the next ones (synced), or the first lines (plain). The lines glide up as the song
// moves on (they jump with reduced motion). Tap opens full-screen lyrics. While the lyrics load
// it shows placeholder bars; a song without lyrics gets a one-line note instead of an empty card.
T.AbstractButton {
    id: card
    /** The LyricsModel Now Playing owns. */
    property var lyrics: null
    /** How many lyric lines show. */
    property int lines: 3

    readonly property bool ready: lyrics !== null && lyrics.status === "ready"
    readonly property bool synced: ready && lyrics.synced
    readonly property bool loading: lyrics !== null && (lyrics.status === "loading" || lyrics.status === "idle")
    readonly property bool none: lyrics !== null && (lyrics.status === "none" || lyrics.status === "error")
    readonly property int firstShown: synced ? Math.max(0, lyrics.lineIndex) : 0
    readonly property real lineHeight: MTokens.lineHeight("titleSmall")

    focusPolicy: Qt.StrongFocus
    enabled: lyrics !== null && !none
    implicitWidth: 320
    implicitHeight: none ? Math.max(MTokens.touchTarget, noneText.implicitHeight + 2 * MTokens.space.s) : heightFor(lines)
    /** The card's height with n lyric lines (Now Playing picks n from the room it has). */
    function heightFor(n) { return header.height + MTokens.space.s + n * (lineHeight + MTokens.space.xs) + MTokens.space.m * 2 }
    Accessible.role: Accessible.Button
    Accessible.name: ready ? qsTr("Lyrics: %1").arg(currentText) : none ? noneText.text : qsTr("Lyrics")
    Accessible.description: enabled ? qsTr("Double-tap to open the lyrics") : ""
    Accessible.onPressAction: card.clicked()

    /** The line shown first (spoken by TalkBack). */
    readonly property string currentText: preview.currentItem ? preview.currentItem.text : ""

    background: Rectangle {
        radius: MTokens.radius.l
        color: card.none ? "transparent" : Qt.alpha(Theme.textPrimary, 0.07)
        MStateLayer { radius: parent.radius; pressed: card.pressed }
        FocusRing { anchors.fill: parent; shown: card.visualFocus; radius: parent.radius + 3 }
    }
    contentItem: Item {
        MText {
            id: noneText
            visible: card.none
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            role: "body"
            secondary: true
            wrapMode: Text.Wrap
            maximumLineCount: 2
            text: card.lyrics && card.lyrics.status === "error" ? qsTr("Couldn't load the lyrics") : qsTr("No lyrics for this song")
        }
        Item {
            id: header
            visible: !card.none
            x: MTokens.space.l
            y: MTokens.space.m
            width: parent.width - 2 * MTokens.space.l
            height: Math.max(MTokens.iconSmall, headerText.implicitHeight)
            Row {
                spacing: MTokens.space.s
                anchors.verticalCenter: parent.verticalCenter
                Icon { name: "lyrics"; size: MTokens.iconSmall; color: Theme.textSecondary; anchors.verticalCenter: parent.verticalCenter }
                MText { id: headerText; role: "label"; secondary: true; text: qsTr("Lyrics"); anchors.verticalCenter: parent.verticalCenter }
            }
            Icon { anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter; name: "chevron-up"; size: MTokens.iconSmall; color: Theme.textSecondary }
        }
        Item {
            id: body
            visible: !card.none
            anchors.top: header.bottom
            anchors.topMargin: MTokens.space.s
            x: MTokens.space.l
            width: parent.width - 2 * MTokens.space.l
            height: card.lines * (card.lineHeight + MTokens.space.xs)
            clip: true
            // Placeholder bars while loading.
            Column {
                visible: card.loading
                spacing: MTokens.space.s
                Repeater {
                    model: card.lines
                    delegate: Rectangle {
                        required property int index
                        width: body.width * [0.75, 0.55, 0.65][index % 3]
                        height: card.lineHeight - MTokens.space.s
                        radius: MTokens.radius.xs
                        color: Qt.alpha(Theme.textPrimary, 0.08)
                    }
                }
            }
            ListView {
                id: preview
                objectName: "lyricsPreview"
                anchors.fill: parent
                interactive: false
                visible: card.ready
                model: card.lyrics && card.lyrics.status === "ready" ? card.lyrics : null
                currentIndex: card.firstShown
                highlightFollowsCurrentItem: true
                highlightRangeMode: ListView.StrictlyEnforceRange
                preferredHighlightBegin: 0
                preferredHighlightEnd: card.lineHeight
                highlightMoveDuration: Theme.motion.slow
                highlight: Item {}
                Accessible.ignored: true
                delegate: MText {
                    required property int index
                    required text
                    width: preview.width
                    height: text === "" ? 0 : implicitHeight + MTokens.space.xs
                    visible: text !== ""
                    role: "titleSmall"
                    font.weight: index === card.firstShown && card.synced ? Font.Bold : Font.Medium
                    color: index === card.firstShown || !card.synced ? Theme.textPrimary : Theme.textSecondary
                    // A long line wraps once; the whole of it is one tap away.
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                }
            }
        }
    }
}
