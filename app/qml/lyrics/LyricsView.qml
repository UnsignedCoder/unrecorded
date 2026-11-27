pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import YtmDesktop

// The lyrics view (8.4): Now Playing's side panel and the full-screen view. Skins can replace
// it (SkinManager component "LyricsView"); the shell hands it `lyrics` (a LyricsModel) and the
// palette after load.
//
// Per frame: one LyricsModel.tick() from a FrameAnimation (C++: interpolate the clock, Locate
// once, emit what changed). The ListView keeps its delegates; nothing here runs JS per frame
// except the active word's fill binding. Auto-scroll is a NumberAnimation on contentY, started
// only when the active line changes.
//
// Share mode (8.5.1): "Share lyrics" turns the list into a selection list (click, Shift+click,
// drag, double-click or "Select verse" for a verse); "Create card" opens the card editor
// (PlayerUi.lyricsShareOpen).
Item {
    id: view
    /** The LyricsModel. */
    property var lyrics: null
    /** Full-screen layout (bigger text, more room). */
    property bool fullScreen: false
    /** Album palette for the animated background: a PaletteExtractor (or anything with dark/vibrant/muted/dominant/ready). */
    property var paletteSource: null
    readonly property bool paletteReady: paletteSource !== null && paletteSource.ready
    readonly property color paletteDark: paletteReady ? paletteSource.dark : Theme.surface
    readonly property color paletteVibrant: paletteReady ? paletteSource.vibrant : Theme.surfaceRaised
    readonly property color paletteMuted: paletteReady ? paletteSource.muted : Theme.background
    readonly property color paletteDominant: paletteReady ? paletteSource.dominant : Theme.surface
    /** Draw the animated palette background (off when the host already has one). */
    property bool showBackdrop: true
    /** Share selection mode. */
    property bool selecting: false
    /** The user scrolled: auto-scroll is paused and "Back to now" shows. */
    property bool manualScroll: false
    /** Row the last selection click landed on ("Select verse" uses it). */
    property int lastSelectedRow: -1

    readonly property string fontSize: (AppSettings.revision >= 0 ? AppSettings.value("lyrics.font_size") : "") || "medium"
    readonly property real fontPx: {
        const base = fontSize === "small" ? Theme.font.headline * 0.85 : fontSize === "large" ? Theme.font.display : Theme.font.headline
        return fullScreen ? base * 1.5 : base
    }
    /** One space at the lyric font, measured once for every row. */
    readonly property real spaceWidth: metrics.advanceWidth(" ")
    readonly property bool ready: lyrics !== null && lyrics.status === "ready" && list.count > 0
    readonly property bool synced: ready && lyrics.synced

    signal fullScreenToggled()

    FontMetrics {
        id: metrics
        font.family: Theme.fontFamily
        font.pixelSize: view.fontPx
        font.weight: Font.Bold
    }

    Accessible.role: Accessible.Pane
    Accessible.name: qsTr("Lyrics")

    function setFontSize(value) {
        AppSettings.setValue("lyrics.font_size", value)
    }
    /** Scrolls so the active line sits about a third from the top. */
    function scrollToActive(animated) {
        if (!lyrics || !synced || selecting)
            return
        const i = lyrics.lineIndex
        let target = list.originY
        if (i >= 0) {
            const item = list.itemAtIndex(i)
            if (!item) {
                // Far away (not instantiated yet): jump there, then settle.
                list.positionViewAtIndex(i, ListView.Beginning)
                list.contentY = Math.max(list.originY, list.contentY - list.height / 3)
                return
            }
            target = item.y - list.height / 3
        }
        const maxY = list.originY + Math.max(0, list.contentHeight - list.height)
        target = Math.max(list.originY, Math.min(maxY, target))
        scrollAnim.stop()
        if (!animated || Theme.motion.slow === 0) {
            list.contentY = target
            return
        }
        scrollAnim.from = list.contentY
        scrollAnim.to = target
        scrollAnim.start()
    }
    function backToNow() {
        manualScroll = false
        scrollToActive(true)
    }
    function seekToLine(row) {
        const target = lyrics ? lyrics.seekTarget(row) : -1
        if (target < 0)
            return
        PlayerBridge.seek(target)
        lyrics.resync(target)
        backToNow()
    }
    function startSharing() {
        if (!ready)
            return
        manualScroll = true
        selecting = true
        // Start from the line playing now, so "Create card" right away shares what you hear.
        if (lyrics.selectedCount === 0 && lyrics.lineIndex >= 0) {
            lyrics.clickSelect(lyrics.lineIndex, false)
            lastSelectedRow = lyrics.lineIndex
        }
    }
    function stopSharing() {
        selecting = false
        backToNow()
    }

    onSelectingChanged: if (lyrics) lyrics.clearSelection()
    onFontPxChanged: settle.restart()
    onVisibleChanged: if (visible) settle.restart()
    onLyricsChanged: settle.restart()
    onWidthChanged: if (!manualScroll) settle.restart()

    // Re-place the active line once layout has settled (after a resize, a new document, ...).
    // A zero-interval Timer, not Qt.callLater: the `Qt` global fails in this static module (QT_UI.md 6.4).
    Timer {
        id: settle
        interval: 0
        onTriggered: view.scrollToActive(false)
    }

    Connections {
        target: view.lyrics
        function onCursorChanged() {
            if (!view.manualScroll && !view.selecting)
                view.scrollToActive(true)
        }
        function onStatusChanged() {
            // A new song (or a reload) mid-selection ends the selection, and says so: the lines
            // picked belonged to the previous lyrics (ADR-0179). The card editor, once open,
            // works from its own snapshot and is not affected.
            if (view.selecting && !PlayerUi.lyricsShareOpen)
                EngineBridge.showToast(qsTr("The song changed, so the lyrics selection was cleared."))
            view.selecting = false
            view.manualScroll = false
            settle.restart()
        }
    }

    // Closing the card editor (X, Esc) ends the whole share flow: the selection is cleared and
    // the view goes back to following the song (ADR-0179). Cancel in selection mode does the same.
    Connections {
        target: PlayerUi
        function onLyricsShareOpenChanged() {
            if (!PlayerUi.lyricsShareOpen && view.selecting)
                view.stopSharing()
        }
    }

    // The clock: one tick per display frame while playing, four a second while paused (so a
    // seek while paused still moves the highlight). Nothing runs while hidden or unsynced.
    FrameAnimation {
        running: view.visible && view.synced && view.lyrics.playing
        onTriggered: view.lyrics.tick()
    }
    Timer {
        interval: 250
        repeat: true
        running: view.visible && view.synced && !view.lyrics.playing
        onTriggered: view.lyrics.tick()
    }

    LyricsBackdrop {
        anchors.fill: parent
        visible: view.showBackdrop
        animated: view.visible
        color0: view.paletteReady ? view.paletteDark : Theme.surface
        color1: view.paletteReady ? view.paletteVibrant : Theme.surfaceRaised
        color2: view.paletteReady ? view.paletteMuted : Theme.background
        color3: view.paletteReady ? view.paletteDominant : Theme.surface
        shade: 0.45
    }

    // --- Toolbar ---
    Label {
        id: selectionLabel
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: view.fullScreen ? Theme.spacing.xl : Theme.spacing.m
        visible: view.selecting
        // Wrapped, not elided: the hint is long in the side panel. No explicit height (it was a
        // binding loop with the text layout): the toolbar anchors to this only while selecting.
        wrapMode: Text.Wrap
        elide: Text.ElideNone
        role: "title"
        text: view.lyrics && view.lyrics.selectedCount > 0
              ? (view.lyrics.selectedCount === 1 ? qsTr("1 line selected") : qsTr("%1 lines selected").arg(view.lyrics.selectedCount))
              : qsTr("Select lines to share: click a line, then the lines next to it (Shift+click fills up to a line); double-click picks a verse")
    }
    RowLayout {
        id: bar
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: view.selecting ? selectionLabel.bottom : parent.top
        anchors.leftMargin: view.fullScreen ? Theme.spacing.xl : Theme.spacing.m
        anchors.rightMargin: anchors.leftMargin
        anchors.topMargin: view.selecting ? Theme.spacing.s : (view.fullScreen ? Theme.spacing.l : anchors.leftMargin)
        spacing: Theme.spacing.s

        // Normal mode: share, sync nudge, text size, full screen.
        Button {
            visible: !view.selecting
            enabled: view.ready
            variant: "tonal"
            iconName: "share"
            text: qsTr("Share lyrics")
            onClicked: view.startSharing()
        }
        Item { Layout.fillWidth: true; visible: !view.selecting }
        Row {
            visible: !view.selecting && view.synced
            spacing: 0
            IconButton {
                iconName: "remove"
                iconSize: 18
                toolTip: qsTr("Lyrics earlier (−50 ms)")
                onClicked: view.lyrics.nudgeOffset(-50)
            }
            Label {
                anchors.verticalCenter: parent.verticalCenter
                width: Math.max(implicitWidth, 64)
                horizontalAlignment: Text.AlignHCenter
                role: "caption"
                secondary: view.lyrics === null || view.lyrics.offsetMs === 0
                text: view.lyrics === null || view.lyrics.offsetMs === 0 ? qsTr("In sync")
                      : (view.lyrics.offsetMs > 0 ? "+" : "−") + Math.abs(view.lyrics.offsetMs) + " ms"
                Accessible.name: qsTr("Lyrics offset %1 milliseconds").arg(view.lyrics ? view.lyrics.offsetMs : 0)
            }
            IconButton {
                iconName: "add"
                iconSize: 18
                toolTip: qsTr("Lyrics later (+50 ms)")
                onClicked: view.lyrics.nudgeOffset(50)
            }
        }
        IconButton {
            id: sizeButton
            visible: !view.selecting
            iconName: "text-size"
            toolTip: qsTr("Text size: %1").arg(view.fontSize === "small" ? qsTr("small") : view.fontSize === "large" ? qsTr("large") : qsTr("medium"))
            onClicked: view.setFontSize(view.fontSize === "small" ? "medium" : view.fontSize === "medium" ? "large" : "small")
        }
        IconButton {
            visible: !view.selecting
            iconName: view.fullScreen ? "fullscreen-exit" : "fullscreen"
            toolTip: view.fullScreen ? qsTr("Exit full screen (Esc)") : qsTr("Full screen lyrics")
            onClicked: view.fullScreenToggled()
        }

        // Selection mode: what to do with the selection (the count is on the row above).
        Item { Layout.fillWidth: true; visible: view.selecting }
        Button {
            visible: view.selecting
            enabled: view.lastSelectedRow >= 0
            variant: "text"
            text: qsTr("Select verse")
            onClicked: view.lyrics.selectVerse(view.lastSelectedRow)
        }
        Button {
            visible: view.selecting
            variant: "text"
            text: view.lyrics && view.lyrics.selectedCount === list.count ? qsTr("Clear") : qsTr("Select all")
            onClicked: view.lyrics.selectedCount === list.count ? view.lyrics.clearSelection() : view.lyrics.selectAll()
        }
        Button {
            visible: view.selecting
            variant: "tonal"
            text: qsTr("Cancel")
            onClicked: view.stopSharing()
        }
        Button {
            visible: view.selecting
            enabled: view.lyrics !== null && view.lyrics.selectedCount > 0
            iconName: "image"
            text: qsTr("Create card")
            onClicked: PlayerUi.lyricsShareOpen = true
        }
    }

    // In the full-screen card the toolbar is the card's header: a hairline sets it off.
    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: bar.bottom
        anchors.topMargin: Theme.spacing.m
        height: 1
        visible: view.fullScreen
        color: Theme.hairline
    }

    // --- Lines ---
    ListView {
        id: list
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: bar.bottom
        anchors.bottom: parent.bottom
        anchors.leftMargin: view.fullScreen ? Math.max(Theme.spacing.xxl, (view.width - 1100) / 2) : Theme.spacing.l
        anchors.rightMargin: anchors.leftMargin
        anchors.topMargin: view.fullScreen ? Theme.spacing.m + 1 : Theme.spacing.s
        clip: true
        visible: view.ready
        model: view.lyrics
        spacing: view.fontPx * 0.45
        boundsBehavior: Flickable.StopAtBounds
        // Keep built rows around: rows are cheap, and rebuilding them while scrolling isn't.
        cacheBuffer: Math.max(0, height * 2)
        reuseItems: false
        Accessible.role: Accessible.List
        Accessible.name: qsTr("Lyrics")
        activeFocusOnTab: true
        keyNavigationEnabled: true

        // Room above the first line and below the last, so either can sit a third from the top.
        header: Item { width: list.width; height: view.synced ? list.height / 3 : Theme.spacing.m }
        footer: Item {
            width: list.width
            height: attribution.implicitHeight + (view.synced ? list.height * 0.55 : Theme.spacing.xxl)
            Label {
                id: attribution
                y: Theme.spacing.xl
                width: parent.width
                wrapMode: Text.Wrap
                role: "caption"
                secondary: true
                text: view.lyrics ? view.lyrics.attribution : ""
            }
        }
        delegate: LyricsLine {
            lyrics: view.lyrics
            fontPx: view.fontPx
            selecting: view.selecting
            rowGap: list.spacing
            spaceWidth: view.spaceWidth
            onSeekRequested: (row) => view.seekToLine(row)
            onSelectRequested: (row, extend) => {
                view.lyrics.clickSelect(row, extend)
                view.lastSelectedRow = row
            }
        }

        onMovementStarted: {
            scrollAnim.stop()
            view.manualScroll = true
        }
        NumberAnimation {
            id: scrollAnim
            target: list
            property: "contentY"
            duration: Theme.motion.slow * 2
            easing.type: Easing.InOutCubic
        }
    }

    // Share selection: click, Shift+click (range), drag (range), double-click (verse).
    MouseArea {
        id: selector
        anchors.fill: list
        enabled: view.selecting
        visible: enabled
        preventStealing: true
        cursorShape: Qt.PointingHandCursor
        property int pressRow: -1
        property bool dragging: false
        function rowAt(y) {
            return list.indexAt(list.width / 2, y + list.contentY)
        }
        onPressed: (mouse) => {
            pressRow = rowAt(mouse.y)
            dragging = false
        }
        onPositionChanged: (mouse) => {
            if (pressRow < 0)
                return
            const row = rowAt(Math.max(0, Math.min(height - 1, mouse.y)))
            if (row < 0)
                return
            if (!dragging && row !== pressRow) {
                dragging = true
                view.lyrics.beginDragSelect(pressRow)
            }
            if (dragging) {
                view.lyrics.dragSelectTo(row)
                view.lastSelectedRow = row
            }
            // Near an edge: scroll to keep selecting.
            edgeScroll.direction = mouse.y < height * 0.1 ? -1 : mouse.y > height * 0.9 ? 1 : 0
        }
        onReleased: (mouse) => {
            edgeScroll.direction = 0
            if (!dragging && pressRow >= 0) {
                view.lyrics.clickSelect(pressRow, (mouse.modifiers & Qt.ShiftModifier) !== 0)
                view.lastSelectedRow = pressRow
            }
            pressRow = -1
            dragging = false
        }
        onDoubleClicked: (mouse) => {
            const row = rowAt(mouse.y)
            if (row >= 0) {
                view.lyrics.selectVerse(row)
                view.lastSelectedRow = row
            }
        }
        onWheel: (wheel) => {
            const maxY = list.originY + Math.max(0, list.contentHeight - list.height)
            list.contentY = Math.max(list.originY, Math.min(maxY, list.contentY - wheel.angleDelta.y))
        }
        Timer {
            id: edgeScroll
            property int direction: 0
            interval: 16
            repeat: true
            running: direction !== 0 && selector.pressed
            onTriggered: {
                const maxY = list.originY + Math.max(0, list.contentHeight - list.height)
                list.contentY = Math.max(list.originY, Math.min(maxY, list.contentY + direction * view.fontPx * 0.5))
            }
        }
    }

    // "Back to now": auto-scroll is paused after a manual scroll.
    Button {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: Theme.spacing.xl
        visible: view.synced && view.manualScroll && !view.selecting
        iconName: "chevron-down"
        text: qsTr("Back to now")
        onClicked: view.backToNow()
    }

    // --- States ---
    Column {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: bar.bottom
        anchors.margins: view.fullScreen ? Theme.spacing.xxl : Theme.spacing.l
        anchors.topMargin: Theme.spacing.xl
        spacing: Theme.spacing.l
        visible: view.lyrics !== null && (view.lyrics.status === "loading" || (view.lyrics.status === "idle" && view.lyrics.videoId !== ""))
        Repeater {
            model: 5
            Skeleton {
                required property int index
                width: parent.width * (index % 2 === 0 ? 0.8 : 0.55)
                height: view.fontPx
            }
        }
    }
    EmptyState {
        anchors.centerIn: parent
        width: Math.min(parent.width - Theme.spacing.xl * 2, 360)
        visible: view.lyrics === null || view.lyrics.status === "none" || (view.lyrics.status === "idle" && view.lyrics.videoId === "")
                 || (view.lyrics.status === "ready" && list.count === 0)
        iconName: "lyrics"
        title: view.lyrics && view.lyrics.videoId !== "" ? qsTr("No lyrics for this song") : qsTr("Nothing playing")
        body: view.lyrics && view.lyrics.videoId !== "" ? qsTr("Neither YouTube Music nor LRCLIB has lyrics for it yet.")
                                                        : qsTr("Play something to see its lyrics here.")
    }
    ErrorState {
        anchors.centerIn: parent
        visible: view.lyrics !== null && view.lyrics.status === "error"
        text: qsTr("Couldn't load the lyrics")
        detail: view.lyrics ? view.lyrics.error : ""
        onRetry: view.lyrics.reload()
    }
}
