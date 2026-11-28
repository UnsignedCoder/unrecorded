pragma ComponentBehavior: Bound
import QtQuick
import YtmDesktop

// What sits behind Now Playing and full-screen lyrics (ADR-0162), with a smooth switch between
// the choices (ADR-0189): the palette layer (the host's own: Now Playing's wash, the lyrics
// mesh), the visualizer and the blurred cover, bottom to top, under one shared acrylic tint.
//
// A switch is a cross-fade with no dip and no blank frame:
// - The incoming layer is loaded and ready first: the visualizer is created and running for a
//   frame, the cover is decoded (and blurred on its first draw) before any opacity moves.
// - Only the upper of the two layers fades (twice Theme.motion.slow, InOutCubic: eased at both
//   ends, so no frame carries a front-loaded jump). Going up (palette or visualizer to cover),
//   the cover fades in over the old layer, which stays fully drawn until
//   the cover is opaque and is unloaded then. Going down (cover to visualizer), the visualizer
//   starts under the opaque cover, then the cover fades out.
// - Toggling again mid-fade reverses from the current opacity (the duration scales with the
//   distance left), never snapping.
// - The tint is drawn once over both, so it doesn't jump while the layers trade places.
// - Animation off (Theme.motion.slow 0): the switch is instant.
Item {
    id: root
    /** "visualizer", "cover" or "palette" (the host decides, NowPlaying.backgroundMode). */
    property string mode: "palette"
    /** Layers exist only while true (the host is shown). Turning it on shows `mode` at once. */
    property bool active: true
    /** The visualizer draws and ticks only while true (not covered by another full surface). */
    property bool running: true
    /** Album palette for the visualizer (a PaletteExtractor), or null. */
    property var paletteSource: null
    /** Artwork URL for the cover layer. */
    property string coverUrl: ""
    /** A ready image URL for the cover instead of the thumbnail of `coverUrl` (screenshots, skins). */
    property string coverImageSource: ""
    /** The palette layer's content (drawn when the visualizer is off), or null for none. */
    property Component paletteComponent: null
    /** Cross-fade length for a full 0 to 1 fade: twice the slow token, a background change is a calm one. */
    property int fadeMs: Theme.motion.slow * 2

    /** Opacity of each layer (0..1), bottom to top. */
    property real paletteOpacity: 0
    property real visualizerOpacity: 0
    property real coverOpacity: 0
    /** The layers (tests look inside). */
    readonly property alias paletteLayer: paletteLoader
    readonly property alias visualizerLayer: visualizerLoader
    readonly property alias coverLayer: coverLoader
    /** The visualizer has been created and has run for a frame. */
    property bool visualizerReady: false
    /** A cross-fade is running. */
    readonly property bool fading: paletteFade.running || visualizerFade.running || coverFade.running
    /** Our VisualizerBackground lets us draw its tint; a skin's without `acrylic` draws its own. */
    readonly property bool visualizerTintOwned: visualizerLoader.item !== null && ("acrylic" in visualizerLoader.item)
    /** Opacity of the shared tint: constant while the visualizer and the cover trade places. */
    readonly property real tintOpacity: Math.max(coverOpacity, visualizerTintOwned ? visualizerOpacity : 0)

    /** The first appearance (and every re-activation) is instant: only switches fade. */
    property bool started: false
    /** Layer order, bottom to top. */
    readonly property var order: ["palette", "visualizer", "cover"]

    function opacityOf(i) { return i === 0 ? paletteOpacity : i === 1 ? visualizerOpacity : coverOpacity }
    function setOpacity(i, v) {
        if (i === 0) paletteOpacity = v
        else if (i === 1) visualizerOpacity = v
        else coverOpacity = v
    }
    function fadeOf(i) { return i === 0 ? paletteFade : i === 1 ? visualizerFade : coverFade }
    function readyOf(i) {
        if (i === 0)
            return paletteComponent === null || paletteLoader.status === Loader.Ready
        if (i === 1)
            return visualizerReady
        return coverLoader.item !== null && (coverLoader.item as CoverBackdrop).ready
    }
    /** Fades layer i to v from where it is now. */
    function fade(i, v) {
        const a = fadeOf(i)
        const from = opacityOf(i)
        if (a.running && a.to === v)
            return
        a.stop()
        if (from === v)
            return
        a.to = v
        a.duration = Math.max(1, Math.round(fadeMs * Math.abs(v - from)))
        a.start()
    }
    /** Moves the layers toward `mode` (called on every change of mode or readiness). */
    function sync() {
        const w = order.indexOf(mode)
        if (!active || w < 0 || !readyOf(w))
            return // still loading: called again once it is ready
        if (!started || fadeMs <= 0) {
            started = true
            for (let i = 0; i < 3; ++i) {
                fadeOf(i).stop()
                setOpacity(i, i === w ? 1 : 0)
            }
            return
        }
        let aboveShown = false
        let aboveOpaque = false
        for (let i = w + 1; i < 3; ++i) {
            if (opacityOf(i) > 0) aboveShown = true
            if (opacityOf(i) >= 1) aboveOpaque = true
        }
        if (aboveShown) {
            // The wanted layer is under a shown one: complete it beneath (hidden while that one is
            // opaque), then fade the upper layers out.
            if (aboveOpaque) {
                fadeOf(w).stop()
                setOpacity(w, 1)
            } else {
                fade(w, 1)
            }
            for (let i = w + 1; i < 3; ++i) {
                if (opacityOf(i) > 0)
                    fade(i, 0)
            }
        } else {
            // The wanted layer is on top: it fades in over whatever is under it.
            fade(w, 1)
        }
        settle()
    }
    /** Once the wanted layer is opaque and nothing above it is shown, the layers under it go. */
    function settle() {
        const w = order.indexOf(mode)
        if (w < 0 || opacityOf(w) < 1 || fadeOf(w).running)
            return
        for (let i = w + 1; i < 3; ++i) {
            if (fadeOf(i).running || opacityOf(i) > 0)
                return
        }
        for (let i = 0; i < w; ++i) {
            fadeOf(i).stop()
            setOpacity(i, 0)
        }
    }

    onModeChanged: sync()
    onActiveChanged: {
        started = false
        for (let i = 0; i < 3; ++i) {
            fadeOf(i).stop()
            setOpacity(i, 0)
        }
        sync()
    }
    Component.onCompleted: sync()

    NumberAnimation { id: paletteFade; target: root; property: "paletteOpacity"; easing.type: Easing.InOutCubic; onFinished: root.settle() }
    NumberAnimation { id: visualizerFade; target: root; property: "visualizerOpacity"; easing.type: Easing.InOutCubic; onFinished: root.settle() }
    NumberAnimation { id: coverFade; target: root; property: "coverOpacity"; easing.type: Easing.InOutCubic; onFinished: root.settle() }

    Rectangle {
        anchors.fill: parent
        color: Theme.background
    }
    Loader {
        id: paletteLoader
        objectName: "paletteLoader"
        anchors.fill: parent
        opacity: root.paletteOpacity
        active: root.active && root.paletteComponent !== null && (root.mode === "palette" || root.paletteOpacity > 0)
        sourceComponent: root.paletteComponent
        onLoaded: root.sync()
    }
    Loader {
        id: visualizerLoader
        objectName: "visualizerLoader"
        anchors.fill: parent
        opacity: root.visualizerOpacity
        active: root.active && (root.mode === "visualizer" || root.visualizerOpacity > 0)
        source: SkinManager.revision >= 0 ? SkinManager.componentUrl("VisualizerBackground") : ""
        // Running from the moment it exists (drawn at opacity 0 or under the cover first), so its
        // first visible frame already follows the music.
        onLoaded: readyTimer.restart()
        onStatusChanged: if (status !== Loader.Ready) root.visualizerReady = false
    }
    // One frame of running before a fade may start (a frame interval, not an animation duration).
    Timer {
        id: readyTimer
        interval: 16
        onTriggered: {
            root.visualizerReady = visualizerLoader.item !== null
            root.sync()
        }
    }
    Binding { target: visualizerLoader.item; property: "paletteSource"; value: root.paletteSource; when: visualizerLoader.item !== null }
    Binding { target: visualizerLoader.item; property: "running"; value: root.running; when: visualizerLoader.item !== null }
    Binding { target: visualizerLoader.item; property: "acrylic"; value: false; when: root.visualizerTintOwned }
    Loader {
        id: coverLoader
        objectName: "coverLoader"
        anchors.fill: parent
        opacity: root.coverOpacity
        active: root.active && (root.mode === "cover" || root.coverOpacity > 0)
        sourceComponent: CoverBackdrop {
            url: root.coverUrl
            imageSource: root.coverImageSource !== "" ? root.coverImageSource : (root.coverUrl !== "" ? EngineBridge.artUrl(root.coverUrl, 120) : "")
            tinted: false
            onReadyChanged: root.sync()
        }
        onLoaded: root.sync()
    }
    Rectangle {
        objectName: "backgroundTint"
        anchors.fill: parent
        opacity: root.tintOpacity
        visible: opacity > 0
        color: Theme.visualizerAcrylic
    }
}
