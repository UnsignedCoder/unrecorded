import QtQuick
import QtTest
import YtmDesktop

// Frame times of the new motion (ADR-0150, docs/PERFORMANCE.md "Motion"): the sidebar width
// animation with a card grid reflowing beside it, a queue drag with rows sliding and the ghost
// following, and a page transition. Each scenario records the display-frame intervals
// (FrameAnimation.frameTime) and prints "FRAMES <name>: ..." for the performance doc. The only
// assertions are that frames were rendered: timings depend on the machine and build.
TestCase {
    id: tc
    name: "Frames"
    width: 1280
    height: 820
    visible: true
    when: windowShown

    Router { id: testRouter }
    ListModel { id: cards }
    ListModel { id: rows }

    Component {
        id: sceneComp
        Item {
            width: 1280
            height: 820
            property alias side: side
            property alias grid: grid
            property alias queue: queue
            property alias reorder: helper
            property alias page: pageItem
            property alias pageShift: shift
            Sidebar { id: side; anchors.top: parent.top; anchors.bottom: parent.bottom; width: implicitWidth; router: testRouter }
            Item {
                id: pageItem
                z: -1
                // As in Main.qml: laid out once for the target width, slid while the sidebar animates.
                // naiveReflow anchors it to the animating edge instead (the first version: a relayout per frame).
                anchors.left: parent.left
                anchors.leftMargin: tc.naiveReflow ? side.width : side.targetWidth
                anchors.right: queuePane.left
                height: parent.height
                transform: [Translate { x: side.width - pageItem.anchors.leftMargin }, Translate { id: shift }]
                CardGrid { id: grid; anchors.fill: parent; model: cards }
            }
            Rectangle {
                id: queuePane
                anchors.right: parent.right
                width: 380
                height: parent.height
                color: Theme.surfaceRaised
                ListView {
                    id: queue
                    anchors.fill: parent
                    spacing: 2
                    model: rows
                    interactive: false
                    DragReorder { id: helper; pitch: 58; count: queue.count }
                    delegate: Item {
                        id: row
                        required property int index
                        required property var model
                        width: 380
                        height: 56
                        opacity: helper.isDragged(row.index) ? 0 : 1
                        transform: Translate {
                            y: helper.offsetFor(row.index)
                            Behavior on y { NumberAnimation { duration: Theme.motion.list; easing.type: Easing.OutCubic } }
                        }
                        TrackRow { anchors.fill: parent; anchors.leftMargin: 28; track: row.model; showAlbum: false }
                    }
                    Item {
                        parent: queue.contentItem
                        visible: helper.ghostVisible
                        y: helper.ghostY
                        z: 10
                        width: 380
                        height: 56
                        opacity: 0.85
                        Surface { anchors.fill: parent }
                        TrackRow { anchors.fill: parent; anchors.leftMargin: 28; track: helper.from >= 0 ? rows.get(helper.from) : ({}); showAlbum: false }
                    }
                }
            }
        }
    }

    // Frame-interval recorder.
    property bool naiveReflow: false
    property var samples: []
    property bool recording: false
    FrameAnimation {
        running: tc.recording
        onTriggered: if (frameTime > 0) tc.samples.push(frameTime * 1000)
    }
    function startRecording() { samples = []; recording = true }
    function stopRecording(label) {
        recording = false
        const s = samples.slice(1).sort((a, b) => a - b) // the first interval includes setup
        verify(s.length > 5, label + ": frames were rendered")
        const mean = s.reduce((a, b) => a + b, 0) / s.length
        const p = (q) => s[Math.min(s.length - 1, Math.floor(q * s.length))]
        const over = s.filter(v => v > 25).length
        console.log("FRAMES " + label + ": n=" + s.length + " mean=" + mean.toFixed(2) + " p50=" + p(0.5).toFixed(2)
                    + " p95=" + p(0.95).toFixed(2) + " max=" + s[s.length - 1].toFixed(2) + " over25ms=" + over)
        return { mean: mean, max: s[s.length - 1] }
    }

    function initTestCase() {
        AppSettings.setValue("ui.motion.enabled", true)
        AppSettings.setValue("ui.motion.speed", "normal")
        AppSettings.setValue("ui.sidebar.compact", true)
        for (let i = 0; i < 48; ++i)
            cards.append({ kind: "album", title: "Album " + i, subtitle: "Artist " + i, browseId: "MPRE" + i, thumbnail: "", playlistId: "" })
        for (let i = 0; i < 30; ++i)
            rows.append({ title: "Song " + i, artistsText: "Artist", videoId: "v" + i, thumbnail: "", durationLabel: "3:0" + (i % 10) })
    }
    function cleanupTestCase() { AppSettings.setValue("ui.sidebar.compact", true) }

    function test_sidebarToggleWithReflow() {
        const scene = createTemporaryObject(sceneComp, tc)
        wait(200)
        startRecording()
        for (let i = 0; i < 4; ++i) {
            scene.side.toggleCompact()
            wait(Theme.motion.panel + 120)
        }
        stopRecording("sidebar-toggle (48-card page laid out once, slid)")
    }

    // The first version, for the before/after: the page re-laid out on every animation frame.
    function test_sidebarToggleNaiveReflow() {
        naiveReflow = true
        const scene = createTemporaryObject(sceneComp, tc)
        wait(200)
        startRecording()
        for (let i = 0; i < 4; ++i) {
            scene.side.toggleCompact()
            wait(Theme.motion.panel + 120)
        }
        stopRecording("sidebar-toggle-naive (48-card grid reflowing every frame)")
        naiveReflow = false
    }

    function test_queueDrag() {
        const scene = createTemporaryObject(sceneComp, tc)
        wait(200)
        const r = scene.reorder
        startRecording()
        r.begin(2, 2 * 58 + 20)
        // Drag down 9 rows and back up, one step per ~frame, like a pointer.
        for (let y = 2 * 58 + 20; y <= 11 * 58; y += 6) { r.update(y); wait(16) }
        for (let y = 11 * 58; y >= 20; y -= 6) { r.update(y); wait(16) }
        r.cancel()
        wait(Theme.motion.list + 50)
        stopRecording("queue-drag (30 rows sliding + ghost)")
    }

    function test_pageTransition() {
        const scene = createTemporaryObject(sceneComp, tc)
        wait(200)
        startRecording()
        for (let i = 0; i < 4; ++i) {
            scene.page.opacity = 0
            pageAnim.target = scene.pageShift
            pageAnim.from = 24
            pageAnim.to = 0
            pageAnim.restart()
            fadeAnim.target = scene.page
            fadeAnim.restart()
            wait(Theme.motion.page + 80)
        }
        stopRecording("page-transition (fade + 24 px slide of a 48-card page)")
    }
    NumberAnimation { id: pageAnim; property: "x"; duration: Theme.motion.page; easing.type: Easing.OutCubic }
    NumberAnimation { id: fadeAnim; property: "opacity"; from: 0; to: 1; duration: Theme.motion.page; easing.type: Easing.OutCubic }
}
