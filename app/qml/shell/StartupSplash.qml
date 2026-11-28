import QtQuick
import YtmDesktop

// Animated startup (9.11.3, ADR-0085): the mark forms (one fragment shader, brandmark.frag), then
// the name is revealed, then the overlay fades. It plays while the window and the warm-start
// library load come up underneath, so it adds nothing to startup:
//  - no focus, no mouse handling: clicks go straight through to the window under it;
//  - any key or click skips it (Startup.watching, an app-wide filter that consumes nothing);
//  - Theme.motion.splash (1.2 s) on a cold start, half on a warm start; not created when animation is off.
// Driven by FrameAnimation, so it is time-based (a slow frame skips ahead, never stretches) and
// can report how it rendered (Startup.report, numbers in docs/PERFORMANCE.md).
Item {
    id: root

    /** Total length in ms: shortened when the library snapshot already exists. */
    property real duration: Math.max(1, Startup.warmStart ? Theme.motion.splash / 2 : Theme.motion.splash)
    /** 0..1 through the animation. */
    property real t: 0
    /** True once it has finished or was skipped (then the item hides itself). */
    property bool done: false
    /**
     * The window's content is complete underneath (ADR-0210). Until it is, the animation holds
     * where its fade would begin, so the fade reveals the first page, never an empty window.
     */
    property bool contentReady: true
    /** Where the fade begins (0..1). */
    readonly property real fadeFrom: 0.79
    /** The longest it waits for the content before fading anyway (ms of wall time). */
    property int maxHoldMs: 8000

    /** Ends it now (a key or click). */
    function skip() {
        if (done)
            return
        finish(true)
    }

    function finish(skipped) {
        clock.stop()
        Startup.watching = false
        Startup.report(clock.frames, clock.elapsedMs, clock.worstMs, skipped)
        done = true
    }

    visible: !done
    opacity: t < fadeFrom ? 1 : Math.max(0, 1 - (t - fadeFrom) / (1 - fadeFrom)) // fade over the last ~21 %
    Accessible.ignored: true // decoration only: screen readers go straight to the window

    Rectangle {
        anchors.fill: parent
        color: Theme.background
    }

    Column {
        anchors.centerIn: parent
        anchors.verticalCenterOffset: -Theme.spacing.l
        spacing: Theme.spacing.m

        ShaderEffect {
            id: mark
            anchors.horizontalCenter: parent.horizontalCenter
            width: Math.round(Math.min(root.width, root.height) * 0.22)
            height: width
            // Forming takes the first 58 % of the time.
            property real progress: Math.min(1, root.t / 0.58)
            // Brand colours (tools/brand/make_brand.py), not theme tokens: the mark looks the same in every theme.
            property color colorFrom: "#2EC4B6"
            property color colorTo: "#7B5CFF"
            fragmentShader: "qrc:/qt/qml/YtmDesktop/shaders/brandmark.frag.qsb"
        }

        // The name, revealed left to right by a clip (a scissor rect: no per-frame text layout).
        Item {
            anchors.horizontalCenter: parent.horizontalCenter
            width: name.implicitWidth
            height: name.implicitHeight
            Item {
                id: reveal
                property real amount: Math.max(0, Math.min(1, (root.t - 0.3) / 0.42))
                width: parent.width * (1 - Math.pow(1 - amount, 3))
                height: parent.height
                clip: true
                Label {
                    id: name
                    role: "headline"
                    text: "Unrecorded"
                    elide: Text.ElideNone
                    font.letterSpacing: 1.5
                    opacity: reveal.amount
                }
            }
        }
    }

    FrameAnimation {
        id: clock
        property int frames: 0
        property real elapsedMs: 0
        property real worstMs: 0
        running: !root.done
        // Animation time: the first frame starts the clock (its interval holds the window's
        // creation), and one step never exceeds 100 ms, so a hitch slows the animation down
        // instead of skipping it. elapsedMs is the real time it played, for the report.
        property real animMs: 0
        onTriggered: {
            const ms = frameTime * 1000
            frames += 1
            if (frames > 1) {
                elapsedMs += ms
                worstMs = Math.max(worstMs, ms)
                animMs += Math.min(ms, 100)
                // Hold before the fade while the content is still being built (ADR-0210).
                if (!root.contentReady && waited.elapsed() < root.maxHoldMs)
                    animMs = Math.min(animMs, root.fadeFrom * root.duration)
            }
            root.t = Math.min(1, animMs / root.duration)
            if (root.t >= 1)
                root.finish(false)
        }
    }

    // Safety net on the wall clock: frames stop when the window isn't exposed (locked session,
    // display off, minimised), and the overlay must never outlive its time because of that.
    // While holding for the content it re-arms itself, up to maxHoldMs in all.
    Timer {
        interval: root.duration + 1000
        running: !root.done
        repeat: true
        onTriggered: {
            if (root.contentReady || waited.elapsed() >= root.maxHoldMs)
                root.finish(false)
        }
    }
    QtObject {
        id: waited
        property real startedAt: Date.now()
        function elapsed() { return Date.now() - startedAt }
    }

    Connections {
        target: Startup
        function onUserInput() { root.skip() }
    }

    Component.onCompleted: Startup.watching = true
}
