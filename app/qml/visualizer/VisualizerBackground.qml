pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Window
import YtmDesktop

// The visualizer background (UI polish 2026-11-27, ADR-0161): the music drawn behind the app,
// under a dark translucent "acrylic" tint. A skin can replace it (SkinManager component
// "VisualizerBackground"); the host sets `running` and may pass a palette.
//
// Per frame: one AudioVisualizer.tick() from a FrameAnimation (C++: one engine spectrum read,
// eight vec4 uniforms, one signal), then one fragment shader drawn into a low-resolution layer
// (Theme.visualizer.resolution, a quarter of the window by default) that is upscaled with
// bilinear filtering. That upscale is the "blur": a real blur of a moving layer would cost a
// multi-pass filter every frame, this costs a sixteenth of the pixels instead.
//
// Nothing runs while minimised, hidden, covered (`running` false), or at rest after playback
// stops (the levels ease to idle, then the animation stops). With motion off (Windows "Animation
// effects", Theme.motion = 0) it is a still palette gradient and the engine tap stays off.
Item {
    id: root
    /** Draw and tick only while true (the host: not covered by another full surface). */
    property bool running: true
    /** "aurora", "bars", "radial" or "waves" (Settings > Appearance > Visualizer). */
    property string style: AppSettings.revision >= 0 ? (AppSettings.value("visualizer.style") || "aurora") : "aurora"
    /** 0..1 how strongly it reacts (Settings, 0..100). */
    property real intensity: AppSettings.revision >= 0 ? Number(AppSettings.value("visualizer.intensity") || 0) / 100 : 0.7
    /** Music is playing (time moves, the idle motion runs). */
    property bool playing: PlayerBridge.playing
    /** Album palette: a PaletteExtractor or anything with dark/vibrant/muted/dominant/ready; null = our own. */
    property var paletteSource: null
    /** The dark acrylic tint over the layer (off when the host draws its own). */
    property bool acrylic: true

    readonly property var colours: paletteSource !== null ? paletteSource : ownPalette
    readonly property bool paletteReady: colours !== null && colours.ready
    readonly property bool motion: Theme.motion.slow > 0
    readonly property bool windowShown: Window.window !== null && Window.visibility !== Window.Minimized && Window.visibility !== Window.Hidden
    /** The engine tap is on and frames are drawn. */
    readonly property bool animating: running && visible && windowShown && motion
    /** False while the fallback player plays (no PCM: the idle animation shows instead). */
    readonly property bool pcmAvailable: viz.pcmAvailable
    readonly property string shaderStyle: ["aurora", "bars", "radial", "waves"].indexOf(style) >= 0 ? style : "aurora"

    // Only when nobody hands us a palette (the window background): one fetch per track.
    PaletteExtractor {
        id: ownPalette
        source: root.paletteSource === null && root.visible ? (PlayerBridge.track.thumbnail || "") : ""
    }

    AudioVisualizer {
        id: viz
        active: root.animating
        playing: root.playing
    }
    FrameAnimation {
        running: root.animating && !viz.settled
        onTriggered: viz.tick()
    }

    // Palette colours ease on a track change instead of jumping.
    QtObject {
        id: tint
        property color dark: root.paletteReady ? root.colours.dark : Theme.surface
        property color vibrant: root.paletteReady ? root.colours.vibrant : Theme.accent
        property color muted: root.paletteReady ? root.colours.muted : Theme.surfaceRaised
        property color dominant: root.paletteReady ? root.colours.dominant : Theme.focus
        Behavior on dark { ColorAnimation { duration: Theme.motion.slow * 3 } }
        Behavior on vibrant { ColorAnimation { duration: Theme.motion.slow * 3 } }
        Behavior on muted { ColorAnimation { duration: Theme.motion.slow * 3 } }
        Behavior on dominant { ColorAnimation { duration: Theme.motion.slow * 3 } }
    }

    ShaderEffect {
        id: fx
        objectName: "visualizerShader"
        anchors.fill: parent
        visible: root.motion && root.running
        opacity: Number(Theme.visualizer.opacity)
        property real time: viz.time
        property real aspect: width / Math.max(1, height)
        property real intensity: root.intensity
        property real rms: viz.rms
        property real beat: viz.beat
        property real idle: viz.idle
        property real shade: 0.0
        property vector4d band0: viz.band0
        property vector4d band1: viz.band1
        property vector4d band2: viz.band2
        property vector4d band3: viz.band3
        property vector4d band4: viz.band4
        property vector4d band5: viz.band5
        property vector4d band6: viz.band6
        property vector4d band7: viz.band7
        property color color0: tint.dark
        property color color1: tint.vibrant
        property color color2: tint.muted
        property color color3: tint.dominant
        fragmentShader: "qrc:/qt/qml/YtmDesktop/shaders/visualizer_" + root.shaderStyle + ".frag.qsb"
        // The low-resolution render that the upscale softens (see the header comment).
        readonly property real resolution: Math.max(0.1, Math.min(1, Number(Theme.visualizer.resolution) || 0.25))
        layer.enabled: true
        layer.smooth: true
        layer.textureSize: Qt.size(Math.max(16, Math.round(width * resolution)), Math.max(16, Math.round(height * resolution)))
    }

    // Motion off: a still palette gradient, nothing animated, the tap stays off.
    Rectangle {
        anchors.fill: parent
        visible: !root.motion
        gradient: Gradient {
            GradientStop { position: 0.0; color: tint.dark }
            GradientStop { position: 0.55; color: Qt.darker(tint.muted, 2.4) }
            GradientStop { position: 1.0; color: Theme.background }
        }
    }

    Rectangle {
        anchors.fill: parent
        visible: root.acrylic
        color: Theme.visualizerAcrylic
    }
}
