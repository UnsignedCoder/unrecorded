pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Dialogs
import YtmDesktop

// The share card editor (8.5.2 to 8.6.2): a live preview of the card on the left, the
// template, aspect, colour, layout and footer options on the right, then Save PNG, Copy image
// and Share. The card is the SkinManager component "ShareCard" (skins can restyle it).
//
// Auto-fit (8.5.4): ShareCardRenderer.fitLyrics picks the largest font between maxPx and the
// readability floor minPx for the card's text box. Past the floor the user picks a tall card
// (it grows to fit) or pages (one card per page, Save writes them all).
//
// Snapshot (ADR-0179): the host hands the panel its inputs once, when the styling step opens
// (`snapshot(...)` or plain assignments, never bindings). The preview and every export read only
// these properties, so a track change, a lyrics reload or any player event afterwards leaves the
// card exactly as it was.
Rectangle {
    id: panel
    /** Selected lines ("" = verse break): LyricsModel.selectedLines. */
    property var lines: []
    property string title: ""
    property string artist: ""
    /** Artwork image URL (EngineBridge.artUrl(...)). */
    property string artSource: ""
    property color paletteDark: Theme.surface
    property color paletteVibrant: Theme.accent
    property color paletteMuted: Theme.surfaceRaised
    property color paletteDominant: Theme.surfaceRaised
    /** Largest and smallest lyric size on the 360-unit card (the floor is 48 px in the 3× export). */
    property real maxPx: 32
    property real minPx: 16

    property string template: "art"
    property string aspect: "1:1"
    /** What to do when the text doesn't fit at minPx: "tall" or "pages". */
    property string overflow: "pages"
    property color solidColor: swatches[0]
    /** The Unrecorded mark on the card: "off", "text", "icon" or "both" (ShareCard.mark). */
    property string mark: {
        const saved = AppSettings.revision >= 0 ? AppSettings.value("share.mark") : undefined
        return marks.indexOf(saved) >= 0 ? saved : "text" // remembered between sessions (share.mark)
    }
    /** The mark choices, in the order the control shows them. */
    readonly property var marks: ["off", "text", "icon", "both"]
    property int page: 0
    /**
     * Story background (ADR-0189): a 1:1 or 4:5 card exports as a 9:16 image, centred on a
     * backdrop in its style. On by default; 9:16 and tall cards are always one layer.
     */
    property bool story: AppSettings.revision >= 0 ? AppSettings.value("share.story") !== false : true // share.story
    /** The story frame applies to the current size and layout. */
    readonly property bool storyApplies: aspect !== "9:16" && !(overflowing && overflow === "tall")
    readonly property var swatches: ["#3a2b6b", "#0f4c5c", "#7a1f3d", "#1f5f3a", "#8a4b0f", "#23262e", String(paletteVibrant), String(paletteDominant)]
    readonly property var templates: [
        { id: "art", name: qsTr("Blurred art") },
        { id: "palette", name: qsTr("Palette") },
        { id: "solid", name: qsTr("Solid colour") },
        { id: "minimal-dark", name: qsTr("Minimal dark") },
        { id: "minimal-light", name: qsTr("Minimal light") },
        { id: "mesh", name: qsTr("Mesh") }
    ]
    readonly property var aspects: ["1:1", "4:5", "9:16"]
    readonly property var fit: renderer.fitLyrics(lines, 360 - 56, aspectTextHeight, Theme.fontFamily, 700, maxPx, minPx)
    readonly property real aspectTextHeight: (aspect === "9:16" ? 640 : aspect === "4:5" ? 450 : 360) - 56 - 44 - 20
    readonly property bool overflowing: !fit.fits
    readonly property var pages: overflowing && overflow === "pages" ? fit.pages : []
    readonly property alias card: cardLoader.item
    readonly property alias renderer: renderer

    signal closed()

    /**
     * Takes the card's inputs as plain values (copies, so nothing stays bound to the player).
     * @param s {lines, title, artist, artSource, paletteDark, paletteVibrant, paletteMuted, paletteDominant}
     */
    function snapshot(s) {
        lines = (s.lines || []).slice(0)
        title = s.title || ""
        artist = s.artist || ""
        artSource = s.artSource || ""
        if (s.paletteDark !== undefined) paletteDark = s.paletteDark
        if (s.paletteVibrant !== undefined) paletteVibrant = s.paletteVibrant
        if (s.paletteMuted !== undefined) paletteMuted = s.paletteMuted
        if (s.paletteDominant !== undefined) paletteDominant = s.paletteDominant
        solidColor = swatches[0]
    }

    color: Theme.background
    Accessible.role: Accessible.Dialog
    Accessible.name: qsTr("Share lyrics")
    Keys.onEscapePressed: panel.closed()

    onPagesChanged: page = 0

    /** HSL (0..1 each) to "#rrggbb", without the `Qt` global (it fails in this static module). */
    function hslColor(h, s, l) {
        const a = s * Math.min(l, 1 - l)
        function f(n) {
            const k = (n + h * 12) % 12
            const v = l - a * Math.max(-1, Math.min(k - 3, 9 - k, 1))
            const hex = Math.round(v * 255).toString(16)
            return hex.length < 2 ? "0" + hex : hex
        }
        return "#" + f(0) + f(8) + f(4)
    }

    // The card's inputs as Bindings (not Qt.binding: the `Qt` global fails in this static module).
    Binding { target: cardLoader.item; property: "lines"; value: panel.lines; when: cardLoader.item !== null }
    Binding { target: cardLoader.item; property: "pages"; value: panel.pages; when: cardLoader.item !== null }
    Binding { target: cardLoader.item; property: "page"; value: panel.page; when: cardLoader.item !== null }
    Binding { target: cardLoader.item; property: "template"; value: panel.template; when: cardLoader.item !== null }
    Binding { target: cardLoader.item; property: "aspect"; value: panel.aspect; when: cardLoader.item !== null }
    Binding { target: cardLoader.item; property: "tall"; value: panel.overflowing && panel.overflow === "tall"; when: cardLoader.item !== null }
    Binding { target: cardLoader.item; property: "tallTextHeight"; value: panel.fit.tallHeight; when: cardLoader.item !== null }
    Binding { target: cardLoader.item; property: "fontPx"; value: panel.fit.pixelSize; when: cardLoader.item !== null }
    Binding { target: cardLoader.item; property: "lineHeight"; value: panel.fit.lineHeight; when: cardLoader.item !== null }
    Binding { target: cardLoader.item; property: "solidColor"; value: panel.solidColor; when: cardLoader.item !== null }
    Binding { target: cardLoader.item; property: "title"; value: panel.title; when: cardLoader.item !== null }
    Binding { target: cardLoader.item; property: "artist"; value: panel.artist; when: cardLoader.item !== null }
    Binding { target: cardLoader.item; property: "artSource"; value: panel.artSource; when: cardLoader.item !== null }
    Binding { target: cardLoader.item; property: "showMark"; value: panel.mark !== "off"; when: cardLoader.item !== null }
    // A skin's card may only know showMark: hand it `mark` only when it has one.
    Binding { target: cardLoader.item; property: "mark"; value: panel.mark; when: cardLoader.item !== null && ("mark" in cardLoader.item) }
    // A skin's card may not know the story frame either.
    Binding { target: cardLoader.item; property: "story"; value: panel.story; when: cardLoader.item !== null && ("story" in cardLoader.item) }
    Binding { target: cardLoader.item; property: "paletteDark"; value: panel.paletteDark; when: cardLoader.item !== null }
    Binding { target: cardLoader.item; property: "paletteVibrant"; value: panel.paletteVibrant; when: cardLoader.item !== null }
    Binding { target: cardLoader.item; property: "paletteMuted"; value: panel.paletteMuted; when: cardLoader.item !== null }
    Binding { target: cardLoader.item; property: "paletteDominant"; value: panel.paletteDominant; when: cardLoader.item !== null }

    ShareCardRenderer {
        id: renderer
        onFinished: (action, ok, message) => {
            if (message !== "")
                EngineBridge.showToast(message)
        }
    }
    FileDialog {
        id: saveDialog
        title: qsTr("Save the lyrics card")
        fileMode: FileDialog.SaveFile
        nameFilters: [qsTr("PNG image (*.png)")]
        defaultSuffix: "png"
        // Save writes only where the user picks (ShareCardRenderer.SavePathFor checks it again).
        onAccepted: renderer.save(panel.card, selectedFile, Math.max(1, panel.pages.length))
    }

    // --- Header ---
    RowLayout {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: Theme.spacing.xl
        Label { role: "headline"; text: qsTr("Share lyrics"); Layout.fillWidth: true }
        IconButton {
            iconName: "close"
            toolTip: qsTr("Close (Esc)")
            onClicked: panel.closed()
        }
    }

    RowLayout {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: header.bottom
        anchors.bottom: parent.bottom
        anchors.margins: Theme.spacing.xl
        spacing: Theme.spacing.xxl

        // --- Live preview ---
        Item {
            id: previewArea
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumWidth: 240

            Item {
                id: stage
                anchors.fill: parent
                anchors.bottomMargin: pager.visible ? pager.height + Theme.spacing.m : 0
                Loader {
                    id: cardLoader
                    // The card keeps its logical size (no size on the Loader: that would resize the card); the preview
                    // scales it, and the export grabs it unscaled at 3×.
                    readonly property real fitScale: item ? Math.min(stage.width / item.width, stage.height / item.height) : 1
                    anchors.centerIn: parent
                    scale: fitScale
                    source: SkinManager.revision >= 0 ? SkinManager.componentUrl("ShareCard") : ""
                }
            }
            Row {
                id: pager
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.bottom: parent.bottom
                visible: panel.pages.length > 1
                spacing: Theme.spacing.m
                IconButton {
                    iconName: "chevron-left"
                    enabled: panel.page > 0
                    toolTip: qsTr("Previous page")
                    onClicked: panel.page--
                }
                Label {
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("Page %1 of %2").arg(panel.page + 1).arg(panel.pages.length)
                }
                IconButton {
                    iconName: "chevron-right"
                    enabled: panel.page < panel.pages.length - 1
                    toolTip: qsTr("Next page")
                    onClicked: panel.page++
                }
            }
        }

        // --- Options ---
        Flickable {
            Layout.fillHeight: true
            Layout.preferredWidth: 340
            contentHeight: options.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds

            Column {
                id: options
                width: parent.width
                spacing: Theme.spacing.l

                Label { role: "title"; text: qsTr("Style") }
                Flow {
                    width: parent.width
                    spacing: Theme.spacing.s
                    Repeater {
                        model: panel.templates
                        Chip {
                            required property var modelData
                            text: modelData.name
                            checked: panel.template === modelData.id
                            onClicked: panel.template = modelData.id
                        }
                    }
                }

                // Solid colour: swatches plus a hue slider.
                Column {
                    visible: panel.template === "solid"
                    width: parent.width
                    spacing: Theme.spacing.s
                    Flow {
                        width: parent.width
                        spacing: Theme.spacing.s
                        Repeater {
                            model: panel.swatches
                            Rectangle {
                                required property var modelData
                                width: 28
                                height: 28
                                radius: width / 2
                                color: modelData
                                border.width: String(panel.solidColor) === String(color) ? 2 : 0
                                border.color: Theme.textPrimary
                                Accessible.role: Accessible.Button
                                Accessible.name: qsTr("Colour %1").arg(String(modelData))
                                Accessible.checkable: true
                                Accessible.checked: String(panel.solidColor) === String(color)
                                Accessible.onPressAction: panel.solidColor = color
                                TapHandler { onTapped: panel.solidColor = parent.color }
                                // Keyboard (9.8): Tab to a swatch, Enter or Space picks it.
                                activeFocusOnTab: true
                                Keys.onReturnPressed: panel.solidColor = color
                                Keys.onEnterPressed: panel.solidColor = color
                                Keys.onSpacePressed: panel.solidColor = color
                                FocusRing { shown: parent.activeFocus; radius: width / 2 }
                            }
                        }
                    }
                    Label { role: "caption"; secondary: true; text: qsTr("Hue") }
                    Slider {
                        width: parent.width
                        live: true
                        from: 0
                        to: 1
                        Accessible.name: qsTr("Hue")
                        onMoved: panel.solidColor = panel.hslColor(value, 0.55, 0.36)
                    }
                }

                Label { role: "title"; text: qsTr("Size") }
                SegmentedControl {
                    model: panel.aspects
                    accessibleName: qsTr("Card size")
                    currentIndex: panel.aspects.indexOf(panel.aspect)
                    onActivated: (i) => panel.aspect = panel.aspects[i]
                }

                // Story background (ADR-0189): 1:1 and 4:5 fill a 9:16 frame for story posts.
                Toggle {
                    id: storyToggle
                    objectName: "storyToggle"
                    visible: panel.aspect !== "9:16"
                    width: parent.width
                    text: qsTr("Story background")
                    info: qsTr("Exports a 9:16 image: the card centred on a backdrop in its style, so a story fills the phone screen with no black around it.")
                    enabled: panel.storyApplies
                    checked: panel.story
                    onToggled: { panel.story = checked; AppSettings.setValue("share.story", checked) }
                }
                Label {
                    visible: panel.aspect !== "9:16" && !panel.storyApplies
                    width: parent.width
                    wrapMode: Text.Wrap
                    role: "caption"
                    secondary: true
                    text: qsTr("A tall card exports at its own size.")
                }

                // Past the readability floor: tall card or pages, the user's pick.
                Column {
                    visible: panel.overflowing
                    width: parent.width
                    spacing: Theme.spacing.s
                    Label {
                        width: parent.width
                        wrapMode: Text.Wrap
                        secondary: true
                        text: qsTr("That's a lot of lyrics for one card. Make it taller, or split it into pages?")
                    }
                    // Chips, not a SegmentedControl: its sliding highlight is placed while the row is
                    // laid out, and this row appears only once the text overflows.
                    Row {
                        spacing: Theme.spacing.s
                        Chip {
                            text: qsTr("Tall card")
                            checked: panel.overflow === "tall"
                            onClicked: panel.overflow = "tall"
                        }
                        Chip {
                            text: qsTr("Split into pages")
                            checked: panel.overflow === "pages"
                            onClicked: panel.overflow = "pages"
                        }
                    }
                }

                Label { role: "title"; text: qsTr("Unrecorded mark") }
                SegmentedControl {
                    model: [qsTr("Off"), qsTr("Text"), qsTr("Icon"), qsTr("Both")]
                    accessibleName: qsTr("Unrecorded mark")
                    currentIndex: Math.max(0, panel.marks.indexOf(panel.mark))
                    onActivated: (i) => { panel.mark = panel.marks[i]; AppSettings.setValue("share.mark", panel.marks[i]) }
                }

                Label {
                    width: parent.width
                    wrapMode: Text.Wrap
                    role: "caption"
                    secondary: true
                    text: panel.lines.length === 0 ? qsTr("No lines selected.")
                          : qsTr("%1 px text · exports at %2 × %3").arg(Math.round(panel.fit.pixelSize * renderer.scale))
                                .arg(Math.round(360 * renderer.scale)).arg(Math.round((panel.card ? panel.card.height : 0) * renderer.scale))
                }

                Column {
                    width: parent.width
                    spacing: Theme.spacing.s
                    Button {
                        width: parent.width
                        enabled: !renderer.busy && panel.card !== null && panel.lines.length > 0
                        iconName: "download"
                        text: panel.pages.length > 1 ? qsTr("Save %1 PNGs").arg(panel.pages.length) : qsTr("Save PNG")
                        onClicked: {
                            saveDialog.selectedFile = renderer.suggestedSaveUrl(panel.title)
                            saveDialog.open()
                        }
                    }
                    Button {
                        width: parent.width
                        enabled: !renderer.busy && panel.card !== null && panel.lines.length > 0
                        variant: "tonal"
                        iconName: "copy"
                        text: qsTr("Copy image")
                        onClicked: renderer.copy(panel.card, panel.title, panel.artist)
                    }
                    Button {
                        width: parent.width
                        enabled: !renderer.busy && panel.card !== null && panel.lines.length > 0
                        variant: "tonal"
                        iconName: "share"
                        text: qsTr("Share…")
                        onClicked: renderer.share(panel.card, panel.title, panel.artist)
                    }
                    Label {
                        visible: panel.pages.length > 1
                        width: parent.width
                        wrapMode: Text.Wrap
                        role: "caption"
                        secondary: true
                        text: qsTr("Copy and Share use the page shown.")
                    }
                }
            }
        }
    }
}
