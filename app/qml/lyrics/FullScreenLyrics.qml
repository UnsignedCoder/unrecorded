pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Window
import YtmDesktop

// Full-screen lyrics (8.4.1, reworked in the UI polish pass, ADR-0177): the window goes really
// full screen, the title bar and player bar hide, and the lyrics side panel morphs into a
// centred dark acrylic card floating over the full-screen background (the visualizer, the
// blurred cover or the palette mesh, ADR-0162). A compact player sits under the card and fades
// out while the pointer rests.
//
// Now Playing creates one of these on first use and parents it to the window's content item,
// above the title bar and player bar. The morph is one `progress` value (0 = the side panel,
// 1 = the card), animated with Theme.motion.slow and instant with animation off: the card's
// rectangle and radius interpolate between the side panel's rectangle (`originItem`, re-mapped
// whenever the window changes size) and the centred target, so a resize or an interrupted
// toggle retargets smoothly. The lyrics inside are laid out once at the card's final size and
// fade in, so no line re-wraps per frame.
FocusScope {
    id: overlay
    /** Full-screen lyrics are wanted (PlayerUi.lyricsFullScreen). */
    property bool open: false
    /** The side-panel slot the card grows out of and shrinks back into (any Item). */
    property Item originItem: null
    /** "visualizer", "cover" or "palette": what is drawn behind the card (Now Playing decides). */
    property string backgroundMode: "palette"
    /** A PaletteExtractor (or anything with dark/vibrant/muted/dominant/ready). */
    property var paletteSource: null
    /** The LyricsView component (built-in or a skin's). */
    property url lyricsViewUrl
    /** Switch the window itself to full screen and back (off in tests). */
    property bool controlWindow: true
    /** Pointer rest before the compact player hides (ms; a reading delay, not an animation). */
    property int idleMs: 3000

    /** 0 = side panel, 1 = card. */
    property real progress: 0
    /** The card covers the window completely (the bars under it can hide). */
    readonly property bool covering: open && progress >= 1
    /** The loaded LyricsView, or null. */
    readonly property alias lyricsView: lyricsLoader.item
    /** The compact player. */
    readonly property alias player: player
    /** The pointer moved recently. */
    property bool pointerActive: true
    /** Keyboard focus is inside the compact player (it never hides then). */
    readonly property bool focusInPlayer: {
        const f = overlay.Window.activeFocusItem
        return overlay.isInside(player, f)
    }
    /**
     * The pointer counts: its movement shows the player and hovering it keeps it up. Always true in
     * the app; a test turns it off to assert the idle hide while the desktop's real mouse may be
     * moving over the test window (its events are indistinguishable from synthetic ones).
     */
    property bool pointerTracking: true
    /** The pointer is over the compact player (and counts). */
    readonly property bool playerHovered: pointerTracking && player.hovered
    /** The compact player is shown. */
    readonly property bool controlsShown: open && (pointerActive || focusInPlayer || playerHovered || player.interacting)

    /** Asks the host to leave full screen (the card's exit button, the player's, Esc). */
    signal exitRequested()
    /** A LyricsView was (re)loaded into the card: the host wires it (lyricsView). */
    signal lyricsLoaded()

    visible: open || progress > 0
    // Clicks must not fall through to Now Playing while the overlay is up.
    enabled: visible

    // --- Geometry ---
    readonly property real margin: width >= 1600 ? Theme.spacing.xxl * 1.5 : Theme.spacing.xxl
    readonly property real playerGap: Theme.spacing.l
    readonly property real targetWidth: Math.max(0, Math.min(width - margin * 2, Math.max(640, Math.min(1100, width * 0.62))))
    readonly property real targetHeight: Math.max(0, height - margin * 2 - player.implicitHeight - playerGap)
    readonly property real targetX: (width - targetWidth) / 2
    readonly property real targetY: margin
    // The side panel's rectangle in this item's coordinates (per axis: the `Qt` global, so
    // Qt.rect, fails in this static module, QT_UI.md 6.4). Until mapped it is the target.
    property real originX: targetX
    property real originY: targetY
    property real originWidth: targetWidth
    property real originHeight: targetHeight
    readonly property real cardRadius: Theme.radius.l * 2

    function lerp(a, b, t) { return a + (b - a) * t }
    /** True if `item` is `ancestor` or inside it (QQuickItem::isAncestorOf isn't callable from QML). */
    function isInside(ancestor, item) {
        for (let p = item; p !== null && p !== undefined; p = p.parent) {
            if (p === ancestor)
                return true
        }
        return false
    }

    /** Re-maps the side panel's rectangle (after a resize, or when a morph starts). */
    function captureOrigin() {
        if (!originItem || originItem.width <= 0 || originItem.height <= 0) {
            originX = targetX; originY = targetY; originWidth = targetWidth; originHeight = targetHeight
            return
        }
        const p = originItem.mapToItem(overlay, 0, 0)
        originX = p.x; originY = p.y; originWidth = originItem.width; originHeight = originItem.height
    }
    /** Shows the compact player and restarts the idle countdown. */
    function poke() {
        pointerActive = true
        idle.restart()
    }

    // --- Window state ---
    /** What the window was before it went full screen (restored on exit). */
    property int restoreVisibility: Window.Windowed
    /** True while this overlay itself is changing the window state. */
    property bool changingWindow: false
    function enterWindowFullScreen() {
        const w = overlay.Window.window
        if (!controlWindow || !w || w.visibility === Window.FullScreen)
            return
        restoreVisibility = w.visibility === Window.Maximized ? Window.Maximized : Window.Windowed
        changingWindow = true
        w.showFullScreen()
        changingWindow = false
    }
    function exitWindowFullScreen() {
        const w = overlay.Window.window
        if (!controlWindow || !w || w.visibility !== Window.FullScreen)
            return
        changingWindow = true
        if (restoreVisibility === Window.Maximized)
            w.showMaximized()
        else
            w.showNormal()
        changingWindow = false
    }
    Connections {
        target: overlay.Window.window
        // Windows took the window out of full screen (Win+Down, a monitor change): follow it.
        function onVisibilityChanged(visibility) {
            if (overlay.controlWindow && overlay.open && !overlay.changingWindow
                && visibility !== Window.FullScreen && visibility !== Window.Minimized && visibility !== Window.Hidden)
                overlay.exitRequested()
        }
    }

    onOpenChanged: applyOpen()
    // Built on the first entry with `open` already true: start that morph too.
    Component.onCompleted: if (open) applyOpen()
    /** Starts the morph (and the window change) toward the current `open`. */
    function applyOpen() {
        captureOrigin()
        if (open) {
            enterWindowFullScreen()
            poke()
            forceActiveFocus()
        } else {
            exitWindowFullScreen()
        }
        morph.stop()
        if (Theme.motion.slow === 0) {
            progress = open ? 1 : 0
            return
        }
        morph.to = open ? 1 : 0
        morph.start()
    }
    onWidthChanged: reorigin.restart()
    onHeightChanged: reorigin.restart()
    // A zero-interval Timer, not Qt.callLater (QT_UI.md 6.4): layout settles first.
    Timer { id: reorigin; interval: 0; onTriggered: overlay.captureOrigin() }

    NumberAnimation {
        id: morph
        target: overlay
        property: "progress"
        duration: Theme.motion.slow
        easing.type: Easing.OutCubic
    }

    Timer {
        id: idle
        interval: overlay.idleMs
        running: overlay.open && overlay.pointerActive && !overlay.focusInPlayer && !overlay.playerHovered && !player.interacting
        onTriggered: overlay.pointerActive = false
    }

    // Any pointer movement shows the player again; at rest the cursor hides as well.
    HoverHandler {
        enabled: overlay.pointerTracking
        onPointChanged: overlay.poke()
        cursorShape: overlay.open && !overlay.controlsShown ? Qt.BlankCursor : undefined
    }
    Keys.onPressed: (event) => {
        overlay.poke()
        event.accepted = false
    }
    Keys.onEscapePressed: overlay.exitRequested()
    Shortcut {
        sequence: "F11"
        enabled: overlay.covering && !PlayerUi.lyricsShareOpen
        onActivated: overlay.exitRequested()
    }

    // Tab stays inside the overlay because what is under it is out of the focus chain while it
    // covers the window: the title bar and player bar hide, Now Playing is disabled (NowPlaying.qml)
    // and Main.qml already disables the sidebar and page under Now Playing.

    // --- Background: the visualizer, the blurred cover or the palette mesh (ADR-0162) ---
    // Switching between them (the compact player's background toggle, or Settings) cross-fades
    // (ADR-0189).
    /** The background layers (tests look inside). */
    readonly property alias background: backgroundLayers
    FullScreenBackground {
        id: backgroundLayers
        anchors.fill: parent
        opacity: overlay.progress
        active: overlay.visible
        running: overlay.visible
        mode: overlay.backgroundMode
        paletteSource: overlay.paletteSource
        coverUrl: PlayerBridge.track.thumbnail || ""
        paletteComponent: LyricsBackdrop {
            animated: overlay.visible
            readonly property bool ready: overlay.paletteSource !== null && overlay.paletteSource.ready
            color0: ready ? overlay.paletteSource.dark : Theme.surface
            color1: ready ? overlay.paletteSource.vibrant : Theme.surfaceRaised
            color2: ready ? overlay.paletteSource.muted : Theme.background
            color3: ready ? overlay.paletteSource.dominant : Theme.surface
            shade: 0.45
        }
    }

    // --- The card ---
    Item {
        id: card
        x: overlay.lerp(overlay.originX, overlay.targetX, overlay.progress)
        y: overlay.lerp(overlay.originY, overlay.targetY, overlay.progress)
        width: overlay.lerp(overlay.originWidth, overlay.targetWidth, overlay.progress)
        height: overlay.lerp(overlay.originHeight, overlay.targetHeight, overlay.progress)
        Accessible.role: Accessible.Pane
        Accessible.name: qsTr("Full-screen lyrics")

        Surface {
            anchors.fill: parent
            color: Theme.acrylic
            radius: overlay.cardRadius * overlay.progress
            elevated: true
            // The surface itself arrives with the morph; the side panel had none.
            opacity: Math.min(1, overlay.progress * 2)
        }
        // The lyrics are laid out at the final size and revealed through the growing card.
        Item {
            anchors.fill: parent
            clip: true
            Loader {
                id: lyricsLoader
                // Left-aligned like the lyrics: the reveal reads from the start of each line.
                x: 0
                y: 0
                width: overlay.targetWidth
                height: overlay.targetHeight
                opacity: Math.max(0, Math.min(1, (overlay.progress - 0.35) / 0.65))
                active: overlay.visible
                focus: true
                source: overlay.lyricsViewUrl
                onLoaded: overlay.lyricsLoaded()
            }
        }
    }

    // --- Compact player ---
    FullScreenPlayer {
        id: player
        x: overlay.targetX
        width: overlay.targetWidth
        height: implicitHeight
        y: overlay.targetY + overlay.targetHeight + overlay.playerGap + (overlay.controlsShown ? 0 : Theme.spacing.l)
        opacity: overlay.controlsShown ? overlay.progress : 0
        Behavior on opacity { NumberAnimation { duration: Theme.motion.normal; easing.type: Easing.OutCubic } }
        Behavior on y { NumberAnimation { duration: Theme.motion.normal; easing.type: Easing.OutCubic } }
        onExitRequested: overlay.exitRequested()
    }
}
