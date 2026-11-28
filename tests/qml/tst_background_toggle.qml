import QtQuick
import QtTest
import YtmDesktop

// The background switch in Now Playing and full-screen lyrics (ADR-0189): it writes the same
// setting as Settings, the backgrounds cross-fade with both layers drawn mid-way, a second
// toggle reverses from where the fade is, animation off is instant, and with the visualizer off
// the first button turns into the album colours and says why. No engine.
TestCase {
    id: tc
    name: "BackgroundToggle"
    width: 1280
    height: 720
    visible: true
    when: windowShown

    Component { id: nowPlayingComp; NowPlaying { width: 1280; height: 720; fullScreenControlsWindow: false } }
    Component { id: toggleComp; BackgroundToggle {} }
    Component {
        id: backgroundComp
        FullScreenBackground {
            width: 400
            height: 300
            paletteComponent: Rectangle { color: "#336699" }
        }
    }

    property var saved: ({})
    function initTestCase() {
        for (const key of ["visualizer.enabled", "visualizer.fullscreen_background", "ui.motion.enabled", "ui.motion.speed"])
            saved[key] = AppSettings.value(key)
    }
    function cleanupTestCase() {
        for (const key in saved)
            AppSettings.setValue(key, saved[key])
    }
    function init() {
        AppSettings.setValue("visualizer.enabled", true)
        AppSettings.setValue("visualizer.fullscreen_background", "visualizer")
        AppSettings.setValue("ui.motion.enabled", true)
        AppSettings.setValue("ui.motion.speed", "relaxed") // the longest fades: easier to catch mid-way
        PlayerUi.lyricsShareOpen = false
        PlayerUi.lyricsFullScreen = false
        PlayerUi.nowPlayingTab = 1
    }
    function cleanup() {
        PlayerUi.lyricsShareOpen = false
        PlayerUi.lyricsFullScreen = false
        // Every test leaves the settings as it found them (later test files rely on normal motion).
        for (const key in saved)
            AppSettings.setValue(key, saved[key])
    }

    function test_toggleWritesTheSettingBothWays() {
        const t = createTemporaryObject(toggleComp, tc)
        verify(t)
        compare(t.choice, "visualizer")
        verify(t.visualizerButton.active)
        verify(!t.coverButton.active)
        mouseClick(t.coverButton)
        compare(AppSettings.value("visualizer.fullscreen_background"), "cover")
        compare(t.choice, "cover")
        verify(t.coverButton.active)
        // Settings writes the same key: the toggle follows it.
        AppSettings.setValue("visualizer.fullscreen_background", "visualizer")
        compare(t.choice, "visualizer")
        verify(t.visualizerButton.active)
        // Icon buttons with names (their tooltips) for screen readers.
        compare(t.coverButton.Accessible.name, "Cover art behind")
        compare(t.visualizerButton.Accessible.name, "Visualizer behind")
        compare(t.visualizerButton.iconName, "visualizer")
    }

    function test_visualizerOffExplainsAndOffersColours() {
        AppSettings.setValue("visualizer.enabled", false)
        const t = createTemporaryObject(toggleComp, tc)
        verify(!t.visualizerAvailable)
        compare(t.visualizerButton.iconName, "palette")
        verify(t.visualizerButton.toolTip.indexOf("off in Settings") >= 0, t.visualizerButton.toolTip)
        // Still live: cover art and back to the colours.
        verify(t.coverButton.enabled && t.visualizerButton.enabled)
        mouseClick(t.coverButton)
        compare(AppSettings.value("visualizer.fullscreen_background"), "cover")
        mouseClick(t.visualizerButton)
        compare(AppSettings.value("visualizer.fullscreen_background"), "visualizer")
    }

    function test_nowPlayingHasTheToggleAndCrossFades() {
        const np = createTemporaryObject(nowPlayingComp, tc)
        verify(np && np.backgroundToggle)
        verify(np.backgroundToggle.visible)
        const bg = np.background
        compare(bg.mode, "visualizer")
        tryVerify(() => bg.visualizerOpacity === 1 && !bg.fading, 3000)
        // Visualizer to cover: the cover fades in over the visualizer, which stays fully drawn.
        mouseClick(np.backgroundToggle.coverButton)
        compare(bg.mode, "cover")
        tryVerify(() => bg.coverOpacity > 0.1 && bg.coverOpacity < 0.9, 3000)
        verify(bg.visualizerLayer.item !== null && bg.visualizerLayer.item.visible, "the visualizer is still there mid-fade")
        compare(bg.visualizerOpacity, 1)
        verify(bg.coverLayer.item !== null && bg.coverLayer.item.visible, "the cover is there mid-fade")
        fuzzyCompare(bg.tintOpacity, 1, 0.001) // the tint doesn't move
        tryVerify(() => bg.coverOpacity === 1 && !bg.fading, 3000)
        tryVerify(() => bg.visualizerLayer.item === null, 3000) // unloaded once covered
        // Cover to visualizer: started under the cover first, then the cover fades out.
        mouseClick(np.backgroundToggle.visualizerButton)
        tryVerify(() => bg.coverOpacity < 0.9 && bg.coverOpacity > 0.1, 3000)
        verify(bg.visualizerLayer.item !== null && bg.visualizerLayer.item.running, "running before it shows")
        compare(bg.visualizerOpacity, 1)
        fuzzyCompare(bg.tintOpacity, 1, 0.001)
        tryVerify(() => bg.coverOpacity === 0 && !bg.fading, 3000)
        tryVerify(() => bg.coverLayer.item === null, 3000)
    }

    function test_toggleAgainMidFadeReverses() {
        const bg = createTemporaryObject(backgroundComp, tc, { mode: "visualizer" })
        tryVerify(() => bg.visualizerOpacity === 1, 3000)
        bg.mode = "cover"
        tryVerify(() => bg.coverOpacity > 0.3, 3000)
        const reached = bg.coverOpacity
        verify(reached < 1)
        bg.mode = "visualizer"
        // From where it was, downwards: no snap to 0 or 1.
        wait(16)
        verify(bg.coverOpacity > 0 && bg.coverOpacity <= reached + 0.05, "reverses from " + reached + ", now " + bg.coverOpacity)
        compare(bg.visualizerOpacity, 1)
        tryVerify(() => bg.coverOpacity === 0 && !bg.fading, 3000)
    }

    function test_paletteAndCoverWithTheVisualizerOff() {
        AppSettings.setValue("visualizer.enabled", false)
        const bg = createTemporaryObject(backgroundComp, tc, { mode: "palette" })
        tryVerify(() => bg.paletteOpacity === 1, 3000)
        compare(bg.tintOpacity, 0)
        bg.mode = "cover"
        tryVerify(() => bg.coverOpacity > 0.1 && bg.coverOpacity < 0.9, 3000)
        compare(bg.paletteOpacity, 1)
        verify(bg.paletteLayer.item !== null)
        // The tint arrives with the cover (the palette layer has none).
        fuzzyCompare(bg.tintOpacity, bg.coverOpacity, 0.001)
        tryVerify(() => bg.paletteLayer.item === null, 3000)
    }

    function test_animationOffIsInstant() {
        AppSettings.setValue("ui.motion.enabled", false)
        const bg = createTemporaryObject(backgroundComp, tc, { mode: "visualizer" })
        tryVerify(() => bg.visualizerOpacity === 1, 3000)
        bg.mode = "cover"
        tryVerify(() => bg.coverOpacity === 1, 500)
        verify(!bg.fading)
        compare(bg.visualizerOpacity, 0)
    }

    function test_fullScreenLyricsHaveTheToggle() {
        const np = createTemporaryObject(nowPlayingComp, tc)
        PlayerUi.lyricsFullScreen = true
        tryVerify(() => np.fullScreenLayer !== null && np.fullScreenLayer.covering, 3000)
        const layer = np.fullScreenLayer
        const t = layer.player.backgroundToggle
        verify(t && t.visible)
        compare(t.framed, false)
        const bg = layer.background
        compare(bg.mode, "visualizer")
        tryVerify(() => bg.visualizerOpacity === 1 && !bg.fading, 3000)
        mouseClick(t.coverButton)
        compare(AppSettings.value("visualizer.fullscreen_background"), "cover")
        compare(bg.mode, "cover")
        // Now Playing under it follows the same setting.
        compare(np.backgroundMode, "cover")
        tryVerify(() => bg.coverOpacity > 0.1 && bg.coverOpacity < 0.9, 3000)
        verify(bg.visualizerLayer.item !== null)
        tryVerify(() => bg.coverOpacity === 1 && !bg.fading, 3000)
        mouseClick(t.visualizerButton)
        compare(AppSettings.value("visualizer.fullscreen_background"), "visualizer")
        tryVerify(() => bg.coverOpacity === 0 && bg.visualizerOpacity === 1, 3000)
    }
}
