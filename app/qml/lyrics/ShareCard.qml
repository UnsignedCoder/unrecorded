pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Effects
import YtmDesktop

// A lyrics share card (8.5.2 to 8.5.5). Logical size: 360 wide, height from the aspect (1:1,
// 4:5, 9:16) or, for the tall layout, from the text. ShareCardRenderer grabs it at 3×, so a
// 9:16 card is a 1080 × 1920 PNG. Skins can replace it (SkinManager component "ShareCard"):
// keep the properties below and `page`.
//
// No `Qt.` global functions (they fail at runtime in this static module, QT_UI.md 6.4).
// The colours here are the card's own palette, not theme tokens: a card is an image that
// leaves the app, and must look the same whatever theme the sender uses.
Item {
    id: card
    /** Lines of the current page ("" = a blank line between verses). */
    property var lines: []
    /** Pages for multi-page cards ([[line, ...], ...]); empty = one page with `lines`. */
    property var pages: []
    /** Current page (ShareCardRenderer steps it when saving every page). */
    property int page: 0
    /** "art" (blurred artwork), "palette", "solid", "minimal-dark", "minimal-light", "mesh". */
    property string template: "art"
    /** "1:1", "4:5", "9:16". */
    property string aspect: "1:1"
    /** Tall layout: the card grows to fit the text (overrides the aspect). */
    property bool tall: false
    /** Text height the tall layout needs (ShareCardRenderer.fitLyrics tallHeight). */
    property real tallTextHeight: 0
    /** Lyric font size (from fitLyrics) and line height. */
    property real fontPx: 26
    property real lineHeight: 1.18
    /** Solid template colour. */
    property color solidColor: "#3a2b6b"
    /** Footer. */
    property string title: ""
    property string artist: ""
    /** Artwork as a ready image URL (image://thumb/... in the app, file: in tests). */
    property string artSource: ""
    /** The small "Unrecorded" mark. */
    property bool showMark: true
    /** Album palette. */
    property color paletteDark: "#1d1b26"
    property color paletteVibrant: "#6a4bd8"
    property color paletteMuted: "#4a4458"
    property color paletteDominant: "#2b2840"
    /** Artwork loaded (tests and the renderer wait for it). */
    readonly property bool artReady: artSource === "" || artImage.status === Image.Ready || artImage.status === Image.Error

    // --- Card palette ---
    readonly property color inkLight: "#ffffff"
    readonly property color inkDark: "#141317"
    readonly property color minimalDarkBackground: "#141317"
    readonly property color minimalLightBackground: "#f3f1ec"
    readonly property bool lightBackground: template === "minimal-light" || (template === "solid" && luminance(solidColor) > 0.55)
    readonly property color ink: lightBackground ? inkDark : inkLight

    // --- Geometry (card units) ---
    readonly property real padding: 28
    readonly property real footerHeight: 44
    readonly property real gap: 20
    readonly property real textWidth: width - padding * 2
    readonly property real aspectHeight: aspect === "9:16" ? 640 : aspect === "4:5" ? 450 : 360
    /** Text box height for an aspect (SharePanel fits the text to it). */
    readonly property real textBoxHeight: aspectHeight - padding * 2 - footerHeight - gap
    readonly property var shownLines: pages.length > 0 ? (pages[Math.max(0, Math.min(page, pages.length - 1))] || []) : lines

    function luminance(c) {
        return 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b
    }

    width: 360
    height: tall ? Math.max(aspectHeight, padding * 2 + footerHeight + gap + tallTextHeight / 0.97) : aspectHeight
    clip: true

    // --- Backgrounds ---
    Image {
        id: artImage
        anchors.fill: parent
        source: card.artSource
        sourceSize.width: 1088
        sourceSize.height: 1088
        fillMode: Image.PreserveAspectCrop
        asynchronous: true
        visible: false
    }
    Rectangle {
        anchors.fill: parent
        visible: card.template === "art"
        color: card.paletteDark
    }
    MultiEffect {
        anchors.fill: parent
        visible: card.template === "art" && artImage.status === Image.Ready
        source: artImage
        blurEnabled: true
        blurMax: 64
        blur: 1.0
        saturation: 0.15
        brightness: -0.08
    }
    Rectangle {
        anchors.fill: parent
        visible: card.template === "art"
        gradient: Gradient {
            GradientStop { position: 0.0; color: "#40000000" }
            GradientStop { position: 1.0; color: "#b8000000" }
        }
    }
    Rectangle {
        anchors.fill: parent
        visible: card.template === "palette"
        gradient: Gradient {
            GradientStop { position: 0.0; color: card.paletteVibrant }
            GradientStop { position: 0.55; color: card.paletteDominant }
            GradientStop { position: 1.0; color: card.paletteDark }
        }
    }
    Rectangle {
        anchors.fill: parent
        visible: card.template === "solid" || card.template === "minimal-dark" || card.template === "minimal-light"
        color: card.template === "solid" ? card.solidColor : card.template === "minimal-light" ? card.minimalLightBackground : card.minimalDarkBackground
    }
    LyricsBackdrop {
        anchors.fill: parent
        visible: card.template === "mesh"
        animated: false
        stillTime: 2.3
        shade: 0.25
        color0: card.paletteVibrant
        color1: card.paletteDominant
        color2: card.paletteMuted
        color3: card.paletteDark
    }

    // --- Lyrics ---
    Text {
        id: lyricText
        x: card.padding
        y: card.padding
        width: card.textWidth
        height: card.height - card.padding * 2 - card.footerHeight - card.gap
        textFormat: Text.PlainText // lyrics are untrusted text
        text: (card.shownLines || []).join("\n")
        wrapMode: Text.Wrap
        lineHeightMode: Text.ProportionalHeight
        lineHeight: card.lineHeight
        verticalAlignment: card.template === "minimal-dark" || card.template === "minimal-light" ? Text.AlignTop : Text.AlignVCenter
        color: card.ink
        font.family: Theme.fontFamily
        font.pixelSize: card.fontPx
        font.weight: Font.Bold
        clip: true
    }

    // --- Footer: artwork, title, artist, app mark ---
    Item {
        id: footer
        x: card.padding
        y: card.height - card.padding - card.footerHeight
        width: card.textWidth
        height: card.footerHeight

        Rectangle {
            id: thumbFrame
            width: card.footerHeight
            height: card.footerHeight
            radius: 6
            color: card.lightBackground ? "#14000000" : "#1fffffff"
        }
        Rectangle {
            id: thumbMask
            anchors.fill: thumbFrame
            radius: 6
            visible: false
            layer.enabled: true
        }
        MultiEffect {
            anchors.fill: thumbFrame
            source: artImage
            maskEnabled: true
            maskSource: thumbMask
            visible: artImage.status === Image.Ready
        }
        Column {
            anchors.left: thumbFrame.right
            anchors.leftMargin: 12
            anchors.right: mark.visible ? mark.left : parent.right
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            spacing: 2
            Text {
                width: parent.width
                textFormat: Text.PlainText
                text: card.title
                elide: Text.ElideRight
                color: card.ink
                font.family: Theme.fontFamily
                font.pixelSize: 14
                font.weight: Font.DemiBold
            }
            Text {
                width: parent.width
                textFormat: Text.PlainText
                text: card.artist
                elide: Text.ElideRight
                color: card.ink
                opacity: 0.72
                font.family: Theme.fontFamily
                font.pixelSize: 12
            }
        }
        Text {
            id: mark
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            visible: card.showMark
            textFormat: Text.PlainText
            text: "Unrecorded"
            color: card.ink
            opacity: 0.6
            font.family: Theme.fontFamily
            font.pixelSize: 10
            font.weight: Font.DemiBold
            font.letterSpacing: 0.6
        }
        Text {
            anchors.right: parent.right
            anchors.top: parent.top
            visible: card.pages.length > 1
            textFormat: Text.PlainText
            text: (card.page + 1) + "/" + card.pages.length
            color: card.ink
            opacity: 0.6
            font.family: Theme.fontFamily
            font.pixelSize: 10
        }
    }
}
