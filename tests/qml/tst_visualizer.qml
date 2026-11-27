import QtQuick
import QtTest
import YtmDesktop

// Visualizer settings and the full-screen background choice (UI polish 2026-11-27, ADR-0161,
// ADR-0162), in no-engine mode: the settings allowlist and what Now Playing draws behind itself.
TestCase {
    id: tc
    name: "Visualizer"
    width: 1200
    height: 700
    visible: true
    when: windowShown

    Component { id: nowPlayingComp; NowPlaying { width: 1200; height: 700 } }
    Component { id: backgroundComp; VisualizerBackground { width: 400; height: 300 } }

    property var saved: ({})
    function initTestCase() {
        for (const key of ["visualizer.enabled", "visualizer.style", "visualizer.intensity", "visualizer.fullscreen_background"])
            saved[key] = AppSettings.value(key)
    }
    function cleanupTestCase() {
        for (const key in saved)
            AppSettings.setValue(key, saved[key])
    }

    function test_settingsAreAllowlisted() {
        compare(AppSettings.setValue("visualizer.style", "radial"), "")
        compare(AppSettings.value("visualizer.style"), "radial")
        verify(AppSettings.setValue("visualizer.style", "../../evil") !== "", "only the four styles")
        verify(AppSettings.setValue("visualizer.intensity", 101) !== "", "0..100")
        compare(AppSettings.setValue("visualizer.intensity", 40), "")
        verify(AppSettings.setValue("visualizer.fullscreen_background", "video") !== "", "visualizer or cover")
        compare(AppSettings.choices("visualizer.style"), ["aurora", "bars", "radial", "waves"])
    }

    function test_backgroundReadsTheSettings() {
        AppSettings.setValue("visualizer.style", "waves")
        AppSettings.setValue("visualizer.intensity", 40)
        const bg = createTemporaryObject(backgroundComp, tc)
        verify(bg)
        compare(bg.style, "waves")
        compare(bg.shaderStyle, "waves")
        fuzzyCompare(bg.intensity, 0.4, 0.001)
    }

    function test_nowPlayingChoosesItsBackground() {
        const np = createTemporaryObject(nowPlayingComp, tc)
        verify(np)
        AppSettings.setValue("visualizer.enabled", true)
        AppSettings.setValue("visualizer.fullscreen_background", "visualizer")
        compare(np.backgroundMode, "visualizer")
        AppSettings.setValue("visualizer.fullscreen_background", "cover")
        compare(np.backgroundMode, "cover")
        // Cover art is available even with the visualizer off; the visualizer choice falls back to the palette wash.
        AppSettings.setValue("visualizer.enabled", false)
        compare(np.backgroundMode, "cover")
        AppSettings.setValue("visualizer.fullscreen_background", "visualizer")
        compare(np.backgroundMode, "palette")
        // Full-screen lyrics float over a visualizer or cover background and keep their own otherwise.
        AppSettings.setValue("visualizer.enabled", true)
        PlayerUi.lyricsFullScreen = true
        wait(50)
        PlayerUi.lyricsFullScreen = false
    }
}
