import QtQuick
import QtTest
import YtmDesktop

// Lyrics view and share mode (8.4, 8.5) in no-engine mode, on documents given with showDocument.
TestCase {
    id: tc
    name: "Lyrics"
    width: 900
    height: 700
    visible: true
    when: windowShown

    LyricsModel { id: model_ }
    LyricsView {
        id: view
        width: 600
        height: 500
        lyrics: model_
    }
    Component { id: panelComp; SharePanel { width: 900; height: 700 } }
    Component { id: nowPlayingComp; NowPlaying { width: 1200; height: 700 } }

    function syncedDoc(n) {
        const lines = []
        for (let i = 0; i < n; ++i)
            lines.push({ text: "Line " + i + " of the song", startMs: 1000 + i * 2000, endMs: 3000 + i * 2000, verse: Math.floor(i / 4) })
        return { synced: true, attribution: "LRCLIB", lines: lines }
    }

    function init() {
        // The share panel remembers these (share.mark, share.story): start every test from the defaults.
        AppSettings.setValue("share.mark", "text")
        AppSettings.setValue("share.story", true)
        view.selecting = false
        view.manualScroll = false
        model_.previewPositionMs = -1
        PlayerUi.lyricsShareOpen = false
    }

    function test_statesWithoutTrack() {
        model_.showDocument({ synced: false, lines: [] })
        compare(model_.status, "none")
        verify(!view.ready)
    }

    function test_syncedHighlightAndAutoScroll() {
        model_.showDocument(syncedDoc(40))
        compare(model_.status, "ready")
        model_.previewPositionMs = 1000 + 30 * 2000 + 500
        compare(model_.lineIndex, 30)
        // Eased auto-scroll lands the active line about a third from the top.
        const list = findList()
        tryVerify(() => list.itemAtIndex(30) !== null, 3000)
        tryVerify(() => Math.abs(list.itemAtIndex(30).y - list.contentY - list.height / 3) < 4, 3000)
        const line = list.itemAtIndex(30)
        verify(line.isActive)
        compare(line.baseOpacity, 0.42)
        verify(list.itemAtIndex(29).isPast)
        // Attribution is shown in the footer.
        compare(model_.attribution, "LRCLIB")
    }

    function test_manualScrollShowsBackToNow() {
        model_.showDocument(syncedDoc(40))
        model_.previewPositionMs = 1500
        const list = findList()
        mouseWheel(list, 100, 100, 0, -480)
        tryVerify(() => view.manualScroll, 2000)
        tryVerify(() => !list.moving, 3000)
        const contentY = list.contentY
        model_.previewPositionMs = 1000 + 5 * 2000 + 10 // active line changes: no auto-scroll now
        wait(50)
        compare(list.contentY, contentY)
        view.backToNow()
        verify(!view.manualScroll)
    }

    function test_unsyncedIsAPlainList() {
        model_.showDocument({ synced: false, attribution: "Source: test", lines: [{ text: "One" }, { text: "Two" }] })
        model_.previewPositionMs = 5000
        compare(model_.lineIndex, -1)
        const list = findList()
        tryVerify(() => list.itemAtIndex(0) !== null)
        compare(list.itemAtIndex(0).baseOpacity, 0.92)
    }

    function test_shareSelectionByClickShiftAndVerse() {
        model_.showDocument(syncedDoc(12))
        model_.previewPositionMs = 1500 // line 0 playing
        view.startSharing()
        verify(view.selecting)
        compare(model_.selectedCount, 1) // starts with the line playing now
        const list = findList()
        tryVerify(() => list.itemAtIndex(2) !== null)
        const row2 = list.itemAtIndex(2)
        const p = row2.mapToItem(view, 20, row2.height / 2)
        mouseClick(view, p.x + list.x, p.y, Qt.LeftButton, Qt.ShiftModifier)
        compare(model_.selectedCount, 3)
        // Contiguous (ADR-0183): a line away from the block does nothing, and is dimmed.
        tryVerify(() => list.itemAtIndex(6) !== null)
        const row6 = list.itemAtIndex(6)
        const p6 = row6.mapToItem(view, 20, row6.height / 2)
        mouseClick(view, p6.x + list.x, p6.y)
        compare(model_.selectedCount, 3)
        verify(row6.baseOpacity < list.itemAtIndex(3).baseOpacity)
        // Enter on the line just below extends the block (keyboard follows the same rules).
        list.currentIndex = 3
        list.itemAtIndex(3).forceActiveFocus()
        keyClick(Qt.Key_Return)
        compare(model_.selectedCount, 4)
        model_.selectVerse(5) // verse 1 (rows 4..7) touches the block
        compare(model_.selectedCount, 8)
        compare(model_.selectedLines.indexOf(""), 4) // verse break between row 3 and 4
        view.stopSharing()
        compare(model_.selectedCount, 0)
    }

    function test_sharePanelFitsAndPages() {
        const panel = createTemporaryObject(panelComp, tc, { lines: ["Short line", "Another"] })
        verify(panel)
        tryVerify(() => panel.card !== null)
        verify(panel.fit.fits)
        const many = []
        for (let i = 0; i < 80; ++i)
            many.push("A long lyric line number " + i + " that wraps")
        panel.lines = many
        verify(panel.overflowing)
        compare(panel.overflow, "pages")
        verify(panel.pages.length > 1)
        panel.overflow = "tall"
        compare(panel.pages.length, 0)
        compare(panel.overflowing, true)
        compare(panel.card.tall, true)
        compare(panel.card.tallTextHeight, panel.fit.tallHeight)
        verify(panel.card.height > 640, "card height " + panel.card.height + " tall " + panel.fit.tallHeight)
        panel.template = "solid"
        panel.solidColor = panel.hslColor(0.6, 0.55, 0.36)
        compare(String(panel.card.solidColor).length, 7)
        panel.aspect = "9:16"
        compare(panel.card.aspectHeight, 640)
    }

    function test_nowPlayingHostsTheLyricsView() {
        const np = createTemporaryObject(nowPlayingComp, tc)
        verify(np)
        PlayerUi.lyricsFullScreen = true
        wait(50)
        PlayerUi.lyricsFullScreen = false
        PlayerUi.lyricsShareOpen = true
        wait(50)
        PlayerUi.lyricsShareOpen = false
    }

    function findList() {
        for (let i = 0; i < view.children.length; ++i) {
            const c = view.children[i]
            if (c.cacheBuffer !== undefined && c.model !== undefined)
                return c
        }
        return null
    }
}
