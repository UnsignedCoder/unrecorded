import QtQuick
import QtQuick.Window
import QtTest
import YtmDesktop

// Full-screen lyrics as a centred card (ADR-0177), the share card's logo mark (ADR-0178) and the
// share flow's snapshot and close behaviour (ADR-0179). No engine: documents via showDocument.
TestCase {
    id: tc
    name: "FullScreenLyrics"
    width: 1280
    height: 720
    visible: true
    when: windowShown

    Router { id: testRouter }
    QtObject {
        id: fakeChrome
        property bool maximized: false
        property bool maximizeHovered: false
        property bool maximizePressed: false
        function minimize() {}
        function toggleMaximize() {}
        function close() {}
    }
    Component { id: nowPlayingComp; NowPlaying { width: 1280; height: 720; fullScreenControlsWindow: false } }
    Component { id: titleBarComp; TitleBar { width: 1280; router: testRouter; chrome: fakeChrome } }
    Component { id: panelComp; SharePanel { width: 1100; height: 700 } }
    SignalSpy { id: finishedSpy; signalName: "finished" }

    function syncedDoc(n, prefix) {
        const lines = []
        for (let i = 0; i < n; ++i)
            lines.push({ text: prefix + " line " + i, startMs: 1000 + i * 2000, endMs: 3000 + i * 2000, verse: Math.floor(i / 4) })
        return { synced: true, attribution: "LRCLIB", lines: lines }
    }

    function init() {
        PlayerUi.lyricsShareOpen = false
        PlayerUi.lyricsFullScreen = false
        PlayerUi.nowPlayingTab = 1
        // The share panel remembers these (share.mark, share.story): start every test from the defaults.
        AppSettings.setValue("share.mark", "text")
        AppSettings.setValue("share.story", true)
    }
    function cleanup() {
        PlayerUi.lyricsShareOpen = false
        PlayerUi.lyricsFullScreen = false
    }

    function test_cardMorphsInAndBarsHide() {
        const np = createTemporaryObject(nowPlayingComp, tc)
        const bar = createTemporaryObject(titleBarComp, tc)
        verify(np && bar)
        np.lyricsModel.showDocument(syncedDoc(12, "A"))
        verify(bar.visible)
        PlayerUi.lyricsFullScreen = true
        tryVerify(() => np.fullScreenLayer !== null)
        const layer = np.fullScreenLayer
        verify(layer.visible)
        tryVerify(() => layer.covering, 3000)
        // Covering: the title bar is gone (no Tab stops, no caption hit test under the card).
        verify(PlayerUi.lyricsImmersive)
        verify(!bar.visible)
        // The card is centred, inside the window, with the compact player below it.
        tryVerify(() => layer.lyricsView !== null)
        compare(layer.lyricsView.fullScreen, true)
        compare(layer.lyricsView.showBackdrop, false)
        const card = layer.lyricsView.parent.parent.parent // lyricsLoader -> clip -> card
        fuzzyCompare(card.x + card.width / 2, layer.width / 2, 1)
        verify(card.y >= 0 && card.y + card.height + layer.player.height <= layer.height)
        verify(layer.player.y >= card.y + card.height)
        // Exit: the bars come back at once and the card shrinks back into the side panel.
        PlayerUi.lyricsFullScreen = false
        verify(!PlayerUi.lyricsImmersive)
        verify(bar.visible)
        tryVerify(() => !layer.visible, 3000)
        compare(layer.progress, 0)
    }

    function test_morphStartsAtTheSidePanel() {
        const np = createTemporaryObject(nowPlayingComp, tc)
        PlayerUi.lyricsFullScreen = true
        tryVerify(() => np.fullScreenLayer !== null)
        const layer = np.fullScreenLayer
        // The origin is the side panel's slot, right of the artwork.
        verify(layer.originX > layer.width / 3, "origin x " + layer.originX)
        verify(layer.originWidth < layer.width / 2)
        tryVerify(() => layer.covering, 3000)
        PlayerUi.lyricsFullScreen = false
        tryVerify(() => np.panelLyricsView !== null, 3000)
    }

    function test_playerAutoHidesButNotWithFocus() {
        const np = createTemporaryObject(nowPlayingComp, tc)
        PlayerUi.lyricsFullScreen = true
        tryVerify(() => np.fullScreenLayer !== null && np.fullScreenLayer.covering, 3000)
        const layer = np.fullScreenLayer
        layer.idleMs = 150
        // The desktop's real mouse can move over this window while the test runs, and its events
        // look like ours. Hides are asserted with the pointer not counting; pointer-driven shows
        // only with it counting (real motion can only show the player, never fail those).
        layer.pointerTracking = false
        layer.poke()
        verify(layer.controlsShown)
        tryVerify(() => !layer.controlsShown, 3000)
        // Pointer movement brings it back.
        layer.pointerTracking = true
        mouseMove(layer, layer.width / 2, layer.height / 2)
        mouseMove(layer, layer.width / 2 + 20, layer.height / 2 + 5)
        tryVerify(() => layer.controlsShown, 1000)
        layer.pointerTracking = false
        tryVerify(() => !layer.controlsShown, 3000)
        // Keyboard focus inside the player: shown, and it stays shown past the idle delay.
        const firstStop = layer.player.nextItemInFocusChain(true)
        verify(layer.isInside(layer.player, firstStop), "first focus stop in the player")
        firstStop.forceActiveFocus(Qt.TabFocusReason)
        verify(layer.focusInPlayer)
        verify(layer.controlsShown)
        wait(400)
        verify(layer.controlsShown)
    }

    function test_tabStaysInsideTheLayer() {
        const np = createTemporaryObject(nowPlayingComp, tc)
        PlayerUi.lyricsFullScreen = true
        tryVerify(() => np.fullScreenLayer !== null && np.fullScreenLayer.covering, 3000)
        const layer = np.fullScreenLayer
        tryVerify(() => layer.lyricsView !== null)
        layer.forceActiveFocus()
        for (let i = 0; i < 30; ++i) {
            keyClick(Qt.Key_Tab)
            const f = tc.Window.activeFocusItem
            verify(f !== null && layer.isInside(layer, f), "Tab " + i + " left the layer: " + f + " parent " + (f ? f.parent : null) + " prev in layer")
        }
    }

    function test_f11EntersAndLeaves() {
        const np = createTemporaryObject(nowPlayingComp, tc)
        PlayerUi.nowPlayingOpen = true
        PlayerUi.nowPlayingTab = 0
        np.forceActiveFocus()
        keyClick(Qt.Key_F11)
        verify(PlayerUi.lyricsFullScreen)
        compare(PlayerUi.nowPlayingTab, 1) // the card grows out of the Lyrics tab
        tryVerify(() => PlayerUi.lyricsImmersive, 3000)
        keyClick(Qt.Key_F11)
        verify(!PlayerUi.lyricsFullScreen)
        PlayerUi.nowPlayingOpen = false
    }

    function test_windowGoesFullScreenAndBack() {
        const np = createTemporaryObject(nowPlayingComp, tc, { fullScreenControlsWindow: true })
        const w = tc.Window.window
        const before = w.visibility
        PlayerUi.lyricsFullScreen = true
        tryVerify(() => w.visibility === Window.FullScreen, 3000)
        PlayerUi.lyricsFullScreen = false
        tryVerify(() => w.visibility === before, 3000)
    }

    function test_markVariantsRender() {
        const panel = createTemporaryObject(panelComp, tc)
        panel.snapshot({ lines: ["We were singing", "under neon rain"], title: "T", artist: "A" })
        tryVerify(() => panel.card !== null)
        compare(panel.mark, "text")
        compare(panel.card.shownMark, "text")
        const variants = ["off", "text", "icon", "both"]
        for (let i = 0; i < variants.length; ++i) {
            panel.mark = variants[i]
            compare(panel.card.shownMark, variants[i])
            compare(panel.card.showMark, variants[i] !== "off")
            tryVerify(() => panel.card.artReady, 3000) // the icon has decoded
        }
        // An old-style card switch still hides it.
        panel.card.showMark = false
        compare(panel.card.shownMark, "off")
    }

    // Story background (ADR-0189): on by default for 1:1 and 4:5, a 9:16 frame around the card;
    // the preview is the card item itself, so it is the export.
    function test_storyBackgroundFrame() {
        const panel = createTemporaryObject(panelComp, tc)
        panel.snapshot({ lines: ["We were singing", "under neon rain"], title: "T", artist: "A" })
        tryVerify(() => panel.card !== null)
        compare(panel.story, true)
        const toggle = findChild(panel, "storyToggle")
        verify(toggle && toggle.visible && toggle.checked)
        for (const aspect of ["1:1", "4:5"]) {
            panel.aspect = aspect
            verify(panel.card.storyFrame, aspect)
            compare(panel.card.height, 640)
            compare(panel.card.face.height, aspect === "1:1" ? 360 : 450)
            verify(panel.card.face.scale < 1)
        }
        toggle.click() // as the user would (it may sit below the fold of the options list)
        compare(panel.story, false)
        verify(!panel.card.storyFrame)
        compare(panel.card.height, 450)
        compare(panel.card.face.scale, 1)
        panel.story = true
        panel.aspect = "9:16"
        verify(!toggle.visible)
        verify(!panel.card.storyFrame)
        compare(panel.card.height, 640)
        compare(panel.card.face.scale, 1)
    }

    function test_cardIsASnapshot() {
        const np = createTemporaryObject(nowPlayingComp, tc, { track: { title: "First song", artistsText: "First artist", thumbnail: "" } })
        np.lyricsModel.showDocument(syncedDoc(12, "First"))
        np.lyricsModel.clickSelect(2, false)
        np.lyricsModel.clickSelect(3, false)
        PlayerUi.lyricsShareOpen = true
        tryVerify(() => np.sharePanel !== null && np.sharePanel.card !== null)
        const panel = np.sharePanel
        compare(panel.lines, ["First line 2", "First line 3"])
        // The song changes: new track, new lyrics (the selection under the panel is cleared).
        np.track = { title: "Second song", artistsText: "Second artist", thumbnail: "" }
        np.lyricsModel.showDocument(syncedDoc(6, "Second"))
        compare(np.lyricsModel.selectedCount, 0)
        wait(50)
        compare(panel.lines, ["First line 2", "First line 3"])
        compare(panel.card.lines, ["First line 2", "First line 3"])
        compare(panel.card.title, "First song")
        compare(panel.card.artist, "First artist")
        // Copy still produces the snapshot's card.
        finishedSpy.target = panel.renderer
        finishedSpy.clear()
        panel.renderer.copy(panel.card, panel.title, panel.artist)
        finishedSpy.wait(10000)
        compare(finishedSpy.signalArguments[0][1], true)
        compare(panel.title, "First song")
    }

    function test_closingTheCardEndsTheShareFlow() {
        const np = createTemporaryObject(nowPlayingComp, tc)
        np.lyricsModel.showDocument(syncedDoc(12, "A"))
        tryVerify(() => np.panelLyricsView !== null)
        const view = np.panelLyricsView
        np.lyricsModel.previewPositionMs = 1500
        view.startSharing()
        verify(view.selecting)
        np.lyricsModel.clickSelect(1, false)
        compare(np.lyricsModel.selectedCount, 2)
        PlayerUi.lyricsShareOpen = true // Create card
        tryVerify(() => np.sharePanel !== null)
        np.sharePanel.closed() // the X (Esc does the same)
        verify(!PlayerUi.lyricsShareOpen)
        verify(!view.selecting)
        compare(np.lyricsModel.selectedCount, 0)
        verify(!view.manualScroll) // following the song again
    }
}
