import QtQuick
import QtQuick.Templates as T
import QtTest
import YtmDesktop

// Now Playing on the phone (14.6.5): the artwork swipe skips, a swipe down collapses, the seek bar
// (touch and the accessible slider), like / shuffle / repeat, the landscape layout, the "Up next"
// strip and the queue sheet (reorder by drag and by TalkBack action, swipe remove and Clear with
// Undo, "Playing from"), and the lyrics (the preview card, full screen, tap a line to seek, the
// plain fallback, reduced motion). The demo player and made-up lyrics: no engine, no network.
TestCase {
    id: tc
    name: "MobileNowPlaying"
    width: 412
    height: 915
    visible: true
    when: windowShown

    readonly property var demoQueue: [
        { videoId: "demo1", title: "Paper Lanterns", artistsText: "Ivy Marlowe", durationLabel: "3:41", tint: "#7a4b9e" },
        { videoId: "demo2", title: "Northbound Static", artistsText: "The Lowlights", durationLabel: "4:05", tint: "#2f6f8f" },
        { videoId: "demo3", title: "Glasshouse", artistsText: "Ottilie & the Fog", durationLabel: "2:58", tint: "#9a5a2f" },
        { videoId: "demo4", title: "A Slow Year (Live at the Old Mill)", artistsText: "Benedikt Saar, Juno Reyes", durationLabel: "5:12", tint: "#3d7a4f" },
        { videoId: "demo5", title: "Kettle Song", artistsText: "Wren Abernathy", durationLabel: "3:02", tint: "#8a6a2a" }
    ]

    Component {
        id: shellComp
        MShell {
            width: tc.width
            height: tc.height
            accountName: "Alex"
            player: MDemoPlayer { queue: tc.demoQueue }
        }
    }
    Component { id: spyComp; SignalSpy {} }
    function spyOn(target, signalName) { return createTemporaryObject(spyComp, tc, { target: target, signalName: signalName }) }

    function init() {
        AppSettings.setValue("ui.motion.enabled", true)
    }
    function cleanup() {
        AppSettings.setValue("ui.motion.enabled", true)
        MobilePlatform.simulate({ reset: true })
        MOverlays.closeAll()
    }
    function makeShell(props) {
        const shell = createTemporaryObject(shellComp, tc, props || {})
        verify(shell)
        tryVerify(() => shell.currentPage !== null)
        waitForRendering(shell)
        return shell
    }
    /** Opens Now Playing and waits for the slide to finish. */
    function openPlayer(shell) {
        shell.nowPlaying.open(null)
        tryCompare(findChild(shell.nowPlaying, "nowPlayingPanel"), "y", 0)
        waitForRendering(shell)
        return shell.nowPlaying
    }
    function openQueue(shell) {
        shell.queueSheet.openAt(null)
        const panel = findChild(shell.queueSheet, "sheetPanel")
        tryVerify(() => Math.abs(panel.y - shell.queueSheet.restY) < 1)
        const list = findChild(shell.queueSheet, "queueList")
        tryVerify(() => list.count > 0 && list.itemAtIndex(0) !== null)
        waitForRendering(shell)
        return list
    }
    function titles(player) {
        const out = []
        for (let i = 0; i < player.queueModel.count; ++i)
            out.push(player.queueModel.get(i).title)
        return out
    }
    /** A finger-speed drag in window coordinates (mouseDrag's jumps read as a fling). */
    function slowDrag(root, x, y, dx, dy) {
        const steps = 12
        mousePress(root, x, y)
        for (let i = 1; i <= steps; ++i) {
            mouseMove(root, x + dx * i / steps, y + dy * i / steps)
            wait(25)
        }
        wait(120)
        mouseRelease(root, x + dx, y + dy)
    }
    function centre(item, root) { return item.mapToItem(root, item.width / 2, item.height / 2) }
    function visibleItems(root) {
        const out = []
        const walk = item => {
            if (!item || !item.visible || item.opacity === 0)
                return
            out.push(item)
            for (let i = 0; i < item.children.length; ++i)
                walk(item.children[i])
        }
        walk(root)
        return out
    }

    // --- Gestures ---
    function test_artworkSwipeSkipsBothWays() {
        const shell = makeShell()
        const np = openPlayer(shell)
        const art = findChild(np, "nowPlayingArtHolder")
        const p = centre(art, shell)
        compare(shell.player.title, "Paper Lanterns")
        mouseDrag(shell, p.x + 120, p.y, -260, 0, Qt.LeftButton, Qt.NoModifier, 10)
        tryCompare(shell.player, "title", "Northbound Static")
        mouseDrag(shell, p.x - 120, p.y, 260, 0, Qt.LeftButton, Qt.NoModifier, 10)
        tryCompare(shell.player, "title", "Paper Lanterns")
        // A short drag springs back.
        mouseDrag(shell, p.x, p.y, -40, 0, Qt.LeftButton, Qt.NoModifier, 10)
        wait(50)
        compare(shell.player.title, "Paper Lanterns")
        tryCompare(findChild(np, "nowPlayingArt"), "x", 0)
        verify(np.opened)
    }

    function test_swipeDownCollapsesAndShortDragStays() {
        const shell = makeShell()
        const np = openPlayer(shell)
        const title = findChild(np, "nowPlayingTitle")
        const p = centre(title, shell)
        slowDrag(shell, p.x, p.y, 0, 80)
        verify(np.opened, "a short pull springs back")
        tryCompare(np, "dragDown", 0)
        mouseDrag(shell, p.x, p.y, 0, shell.height * 0.5, Qt.LeftButton, Qt.NoModifier, 20)
        tryVerify(() => !np.opened)
        verify(shell.miniPlayer.visible)
    }

    // --- Seek bar ---
    function test_seekBarTapDragAndAccessibleSteps() {
        const shell = makeShell()
        const np = openPlayer(shell)
        const bar = findChild(np, "nowPlayingSeek")
        const area = findChild(bar, "seekTouchArea")
        verify(area.height >= 47.5, "the seek bar's touch target is 48 dp")
        compare(bar.Accessible.role, Accessible.Slider)
        compare(bar.maximumValue, shell.player.duration)
        // Elapsed and remaining.
        compare(findChild(bar, "seekElapsed").text, PlayerUi.formatTime(shell.player.position))
        verify(findChild(bar, "seekRemaining").text.indexOf("−") === 0)
        // A tap near the end seeks there.
        mouseClick(area, area.width * 0.9, area.height / 2)
        verify(Math.abs(shell.player.position - shell.player.duration * 0.9) < shell.player.duration * 0.03)
        // A drag shows the time bubble and seeks only on release.
        const before = shell.player.position
        mousePress(area, area.width * 0.5, area.height / 2)
        mouseMove(area, area.width * 0.3, area.height / 2)
        verify(findChild(bar, "seekBubble").visible)
        compare(shell.player.position, before)
        mouseRelease(area, area.width * 0.3, area.height / 2)
        verify(Math.abs(shell.player.position - shell.player.duration * 0.3) < shell.player.duration * 0.03)
        // TalkBack's increase / decrease and the keyboard step it.
        const at = shell.player.position
        bar.Accessible.increaseAction()
        compare(shell.player.position, at + bar.stepSize)
        bar.Accessible.decreaseAction()
        compare(shell.player.position, at)
        bar.forceActiveFocus()
        keyClick(Qt.Key_Right)
        compare(shell.player.position, at + 5000)
    }

    // --- Rating and modes ---
    function test_likeShuffleRepeatToggle() {
        const shell = makeShell()
        const np = openPlayer(shell)
        const like = findChild(np, "nowPlayingLike")
        const dislike = findChild(np, "nowPlayingDislike")
        mouseClick(like)
        compare(shell.player.like, "like")
        verify(like.Accessible.checked)
        mouseClick(dislike)
        compare(shell.player.like, "dislike")
        verify(!like.Accessible.checked)
        mouseClick(findChild(np, "nowPlayingShuffle"))
        verify(shell.player.shuffle)
        const repeat = findChild(np, "nowPlayingRepeat")
        mouseClick(repeat)
        compare(shell.player.repeat, "all")
        compare(repeat.text, "Repeat all")
        mouseClick(repeat)
        compare(repeat.iconName, "repeat-one")
        mouseClick(findChild(np, "nowPlayingPlayPause"))
        verify(!shell.player.playing)
    }

    function test_contextLinkAndPillAndAnnouncement() {
        const shell = makeShell()
        const np = openPlayer(shell)
        const link = findChild(np, "nowPlayingContext")
        compare(link.text, "Playing from Quick picks")
        mouseClick(link)
        compare(shell.player.contextOpened, 1)
        tryVerify(() => !np.opened, 2000, "Playing from closes Now Playing")
        verify(findChild(np, "nowPlayingPill") !== null)
    }

    function test_washFollowsTheArtworkOrTheme() {
        const shell = makeShell()
        const np = openPlayer(shell)
        // The demo has no artwork, so the wash is its tint (the real player: PaletteExtractor).
        verify(!np.artPalette.ready)
        compare(String(np.washColor), String(shell.player.tint))
        verify(findChild(np, "nowPlayingWash").visible)
    }

    // --- Layout ---
    function test_landscapePutsArtworkBesideControls() {
        const shell = makeShell({ width: 915, height: 412 })
        const np = openPlayer(shell)
        verify(np.landscape)
        const art = findChild(np, "nowPlayingArtHolder")
        const seek = findChild(np, "nowPlayingSeek")
        const a = art.mapToItem(shell, 0, 0)
        const s = seek.mapToItem(shell, 0, 0)
        verify(s.x >= a.x + art.width, "controls sit right of the artwork")
        verify(a.y + art.height <= shell.height, "the artwork fits")
        verify(!findChild(np, "nowPlayingUpNext").visible)
        verify(findChild(np, "nowPlayingQueueButton").visible)
        verify(findChild(np, "nowPlayingLyricsButton").visible)
        const transport = findChild(np, "nowPlayingTransport")
        const t = transport.mapToItem(shell, 0, 0)
        verify(t.y + transport.height <= shell.height, "the transport is on screen")
    }

    function test_portraitFillsTheSpaceUnderTheControls() {
        const shell = makeShell()
        const np = openPlayer(shell)
        const peek = findChild(np, "nowPlayingUpNext")
        const card = findChild(np, "nowPlayingLyricsCard")
        verify(peek.visible)
        verify(card.visible)
        compare(findChild(peek, "upNextTitle").text.indexOf("Northbound Static"), 0)
        const transport = findChild(np, "nowPlayingTransport")
        verify(card.mapToItem(shell, 0, 0).y >= transport.mapToItem(shell, 0, 0).y + transport.height)
        verify(peek.mapToItem(shell, 0, 0).y >= card.mapToItem(shell, 0, 0).y + card.height)
        verify(!findChild(np, "nowPlayingBody").interactive, "it fits a phone without scrolling")
    }

    // --- Queue sheet ---
    function test_upNextOpensTheQueueSheet() {
        const shell = makeShell()
        const np = openPlayer(shell)
        mouseClick(findChild(np, "nowPlayingUpNext"))
        verify(shell.queueSheet.opened)
        compare(MOverlays.top, shell.queueSheet)
        // Back closes the sheet first, then Now Playing.
        shell.goBack()
        verify(!shell.queueSheet.opened)
        verify(np.opened)
    }

    function test_upNextDragsUpIntoTheSheet() {
        const shell = makeShell()
        const np = openPlayer(shell)
        const peek = findChild(np, "nowPlayingUpNext")
        const p = centre(peek, shell)
        slowDrag(shell, p.x, p.y, 0, -120)
        tryVerify(() => shell.queueSheet.opened)
    }

    function test_miniPlayerQueueActionOpensTheSheet() {
        const shell = makeShell()
        const actions = shell.miniPlayer.a11yActions
        const open = actions.find(a => a.name === "Open queue")
        verify(open)
        open.run()
        verify(shell.queueSheet.opened)
    }

    function test_queueRowsTalkBackActionsMoveAndRemove() {
        const shell = makeShell()
        openPlayer(shell)
        const list = openQueue(shell)
        const row = list.itemAtIndex(2)
        const names = row.a11yActions.map(a => a.name)
        verify(names.indexOf("Move up") >= 0 && names.indexOf("Move down") >= 0 && names.indexOf("Remove from queue") >= 0, names.join(","))
        row.a11yActions.find(a => a.name === "Move up").run()
        compare(titles(shell.player)[1], "Glasshouse")
        list.itemAtIndex(1).a11yActions.find(a => a.name === "Move down").run()
        compare(titles(shell.player)[2], "Glasshouse")
        // The first row cannot move up, the last cannot move down.
        verify(!list.itemAtIndex(0).a11yActions.some(a => a.name === "Move up"))
        verify(!list.itemAtIndex(list.count - 1).a11yActions.some(a => a.name === "Move down"))
        // The playing row can't be removed.
        verify(!list.itemAtIndex(0).a11yActions.some(a => a.name === "Remove from queue"))
    }

    function test_swipeRemoveOffersUndo() {
        const shell = makeShell()
        openPlayer(shell)
        const list = openQueue(shell)
        const before = titles(shell.player)
        list.itemAtIndex(3).remove()
        tryCompare(list, "count", before.length - 1)
        verify(titles(shell.player).indexOf(before[3]) < 0)
        verify(shell.snackbar.shown)
        compare(shell.snackbar.actionText, "Undo")
        // The snackbar shows over the sheet.
        verify(shell.snackbar.z > shell.queueSheet.z)
        shell.snackbar.act()
        compare(titles(shell.player), before)
    }

    function test_dragHandleReorders() {
        const shell = makeShell()
        openPlayer(shell)
        const list = openQueue(shell)
        const row = findChild(list.itemAtIndex(1), "queueRow_1")
        const handle = findChild(row, "queueRowHandle")
        verify(handle.width >= 47.5 && handle.height >= 47.5)
        const pitch = shell.queueSheet.rowHeight
        const moved = titles(shell.player)[1]
        mousePress(handle, handle.width / 2, handle.height / 2)
        for (let i = 1; i <= 10; ++i)
            mouseMove(handle, handle.width / 2, handle.height / 2 + i * pitch * 0.2)
        verify(findChild(list, "queueGhost").visible)
        mouseRelease(handle, handle.width / 2, handle.height / 2 + 2 * pitch)
        tryCompare(shell.queueSheet.reorder, "dragging", false)
        compare(titles(shell.player)[3], moved)
    }

    function test_clearQueueOffersUndoAndContextLinks() {
        const shell = makeShell()
        const np = openPlayer(shell)
        openQueue(shell)
        const before = titles(shell.player)
        const clear = findChild(shell.queueSheet, "queueClear")
        compare(clear.Accessible.name, "Clear queue")
        mouseClick(clear)
        compare(shell.player.queueModel.count, 1)
        compare(shell.player.title, before[0])
        verify(!clear.enabled)
        shell.snackbar.act()
        compare(titles(shell.player), before)
        compare(shell.player.title, before[0])
        // "Playing from" goes there and closes the layers.
        const link = findChild(shell.queueSheet, "queueContext")
        compare(link.text, "Playing from Quick picks")
        mouseClick(link)
        compare(shell.player.contextOpened, 1)
        tryVerify(() => !shell.queueSheet.opened && !np.opened)
    }

    function test_tapARowPlaysIt() {
        const shell = makeShell()
        openPlayer(shell)
        const list = openQueue(shell)
        mouseClick(findChild(list.itemAtIndex(2), "queueRowTitle"))
        compare(shell.player.title, "Glasshouse")
        compare(shell.player.queueCurrent, 2)
    }

    // --- Lyrics ---
    function test_lyricsCardPreviewsAndOpensFullScreen() {
        const shell = makeShell()
        const np = openPlayer(shell)
        tryCompare(np.lyrics, "status", "ready")
        verify(np.lyrics.synced)
        const card = findChild(np, "nowPlayingLyricsCard")
        verify(card.enabled)
        verify(card.Accessible.name.indexOf("Lyrics: ") === 0)
        mouseClick(card)
        verify(np.lyricsScreen.opened)
        compare(MOverlays.top, np.lyricsScreen)
        tryCompare(findChild(np.lyricsScreen, "lyricsPanel"), "opacity", 1)
        // The screen stays on while lyrics play (ADR-0325), not while paused.
        shell.player.playing = false
        verify(!MobilePlatform.keepScreenOn)
        shell.player.togglePause()
        verify(shell.player.playing)
        verify(MobilePlatform.keepScreenOn)
        // Back closes the lyrics, then Now Playing.
        shell.goBack()
        verify(!np.lyricsScreen.opened)
        verify(!MobilePlatform.keepScreenOn)
        verify(np.opened)
    }

    function test_tapALineSeeks() {
        const shell = makeShell()
        const np = openPlayer(shell)
        tryCompare(np.lyrics, "status", "ready")
        np.openLyrics()
        const list = findChild(np.lyricsScreen, "lyricsList")
        tryVerify(() => list.count > 6)
        list.positionViewAtIndex(6, ListView.Center)
        waitForRendering(list)
        const line = findChild(list, "lyricLine_6")
        verify(line)
        mouseClick(line)
        compare(shell.player.position, np.lyrics.seekTarget(6))
        tryCompare(np.lyrics, "lineIndex", 6)
        // The view follows the playhead again.
        verify(!np.lyricsScreen.manualScroll)
    }

    function test_lyricsFollowThePlayhead() {
        const shell = makeShell()
        const np = openPlayer(shell)
        tryCompare(np.lyrics, "status", "ready")
        np.openLyrics()
        np.seek(72500)
        tryCompare(np.lyrics, "lineIndex", 10)
        const list = findChild(np.lyricsScreen, "lyricsList")
        tryVerify(() => {
            const line = findChild(list, "lyricLine_10")
            if (!line)
                return false
            const y = line.mapToItem(list, 0, 0).y
            return y > 0 && y < list.height * 0.6
        }, 3000, "the active line is scrolled into view")
    }

    function test_reducedMotionJumpsInsteadOfScrolling() {
        AppSettings.setValue("ui.motion.enabled", false)
        const shell = makeShell()
        const np = openPlayer(shell)
        tryCompare(np.lyrics, "status", "ready")
        np.openLyrics()
        verify(findChild(np.lyricsScreen, "lyricsPanel").opacity === 1, "no fade with reduced motion")
        const list = findChild(np.lyricsScreen, "lyricsList")
        np.seek(95500)
        tryCompare(np.lyrics, "lineIndex", 14)
        // No animated scroll: the list is where it ends up on the next frame.
        const y0 = list.contentY
        wait(60)
        fuzzyCompare(list.contentY, y0, 1)
        verify(!list.moving)
    }

    function test_manualScrollOffersBackToCurrent() {
        const shell = makeShell()
        const np = openPlayer(shell)
        tryCompare(np.lyrics, "status", "ready")
        np.openLyrics()
        const list = findChild(np.lyricsScreen, "lyricsList")
        const back = findChild(np.lyricsScreen, "lyricsBackToCurrent")
        verify(!back.visible)
        const p = centre(list, shell)
        mouseDrag(shell, p.x, p.y + 100, 0, -300, Qt.LeftButton, Qt.NoModifier, 20)
        tryVerify(() => np.lyricsScreen.manualScroll)
        tryVerify(() => back.visible)
        mouseClick(back)
        verify(!np.lyricsScreen.manualScroll)
    }

    function test_plainLyricsAndNoLyrics() {
        const shell = makeShell()
        const np = openPlayer(shell)
        // The third song has plain lyrics: shown, no seeking.
        shell.player.playQueueIndex(2)
        tryCompare(np.lyrics, "status", "ready")
        verify(!np.lyrics.synced)
        np.openLyrics()
        const list = findChild(np.lyricsScreen, "lyricsList")
        tryVerify(() => list.count > 3)
        const before = shell.player.position
        const line = findChild(list, "lyricLine_1")
        mouseClick(line)
        compare(shell.player.position, before)
        compare(line.parent.Accessible.role, Accessible.StaticText)
        np.lyricsScreen.dismiss()
        // The second has none: the card says so and does nothing.
        shell.player.playQueueIndex(1)
        tryCompare(np.lyrics, "status", "none")
        const card = findChild(np, "nowPlayingLyricsCard")
        verify(!card.enabled)
        np.openLyrics()
        tryVerify(() => findChild(np.lyricsScreen, "lyricsMessage").visible)
        compare(findChild(np.lyricsScreen, "lyricsMessage").text, "No lyrics for this song")
    }

    // --- Accessibility at large ---
    function test_nowPlayingA11yActions() {
        const shell = makeShell()
        const np = openPlayer(shell)
        const names = np.a11yActions.map(a => a.name)
        for (const n of ["Pause", "Next", "Previous", "Open queue", "Open lyrics", "Collapse player"])
            verify(names.indexOf(n) >= 0, n)
        np.a11yActions.find(a => a.name === "Next").run()
        compare(shell.player.title, "Northbound Static")
        np.a11yActions.find(a => a.name === "Open queue").run()
        verify(shell.queueSheet.opened)
    }

    function test_fontScale200HasNoClippedText_data() {
        return [
            { tag: "nowplaying", width: 412, height: 915 },
            { tag: "nowplaying-landscape", width: 915, height: 412 },
            { tag: "queue", width: 412, height: 915, queue: true },
            { tag: "lyrics", width: 412, height: 915, lyrics: true }
        ]
    }
    function test_fontScale200HasNoClippedText(data) {
        MobilePlatform.simulate({ fontScale: 2.0 })
        const shell = makeShell({ width: data.width, height: data.height })
        const np = openPlayer(shell)
        let root = np
        if (data.queue) {
            openQueue(shell)
            root = shell.queueSheet
        }
        if (data.lyrics) {
            tryCompare(np.lyrics, "status", "ready")
            np.openLyrics()
            tryCompare(findChild(np.lyricsScreen, "lyricsPanel"), "opacity", 1)
            root = np.lyricsScreen
        }
        waitForRendering(shell)
        let texts = 0
        for (const item of visibleItems(root)) {
            if (!(item instanceof Text) || item.text === "")
                continue
            const p = item.mapToItem(shell, 0, 0)
            if (p.x >= shell.width || p.y >= shell.height || p.x + item.width <= 0 || p.y + item.height <= 0)
                continue
            texts += 1
            tryVerify(() => !item.truncated || item.maximumLineCount > 1 && item.lineCount === item.maximumLineCount,
                      1000, `"${item.text}" is cut off (${data.tag})`)
            tryVerify(() => item.contentHeight <= item.height + 1 || item.wrapMode !== Text.NoWrap && item.height === 0,
                      1000, `"${item.text}" is ${item.contentHeight} tall in ${item.height} (${data.tag})`)
        }
        verify(texts > 3, "checked " + texts + " texts")
        for (const item of visibleItems(root)) {
            if (item instanceof T.AbstractButton && item.enabled && item.width > 0)
                verify(item.width >= 47.5 && item.height >= 47.5, `${item.objectName || item.text} at 200 % (${data.tag})`)
        }
    }

    // --- The sleep timer (14.8.3, ADR-0346): the glyph, the ⋮ entry and the sheet ---
    function openSleepSheet(shell) {
        const sheet = findChild(shell, "sleepTimerSheet")
        verify(sheet)
        tryVerify(() => sheet.opened)
        const panel = findChild(sheet, "sheetPanel")
        tryVerify(() => Math.abs(panel.y - sheet.restY) < 1)
        waitForRendering(shell)
        return sheet
    }

    function test_sleepGlyphShowsTheTimeLeft() {
        const shell = makeShell()
        const np = openPlayer(shell)
        const glyph = findChild(np, "nowPlayingSleep")
        verify(glyph)
        verify(!glyph.visible || glyph.height === 0, "hidden while no timer runs")
        shell.player.startSleepTimer(15)
        tryVerify(() => glyph.visible && glyph.height > 0)
        waitForRendering(shell)
        compare(findChild(np, "nowPlayingSleepText").text, "15:00")
        const text = findChild(np, "nowPlayingSleepText")
        verify(text.width > 20 && glyph.width >= text.x + text.width, "the time left is laid out: " + glyph.width)
        const artist = findChild(np, "nowPlayingArtist")
        verify(glyph.y >= artist.y + artist.height, "under the artist")
        shell.player.sleepAtEndOfTrack()
        compare(findChild(np, "nowPlayingSleepText").text, "End of song")
        compare(glyph.Accessible.name, "Sleep timer: stops at the end of the song")
        shell.player.cancelSleepTimer()
        tryVerify(() => !glyph.visible || glyph.height === 0)
    }

    function test_moreMenuOpensTheSleepTimerSheet() {
        const shell = makeShell()
        const np = openPlayer(shell)
        mouseClick(findChild(np, "nowPlayingMore"))
        const menu = shell.menuHost.sheet
        verify(menu.opened)
        const entry = menu.entries.find(e => e.text === "Sleep timer")
        verify(entry, "Sleep timer in " + menu.entries.map(e => e.text))
        menu.choose(entry)
        verify(!menu.opened)
        const sheet = openSleepSheet(shell)
        verify(!findChild(sheet, "sleep_off").visible)
        mouseClick(findChild(sheet, "sleep_30"))
        verify(!sheet.opened)
        verify(shell.player.sleepTimerActive)
        compare(shell.player.sleepTimerRemaining, 30 * 60000)
        tryCompare(findChild(np, "nowPlayingSleepText"), "text", "30:00")
    }

    function test_trackMenusElsewhereHaveNoSleepTimer() {
        const shell = makeShell()
        shell.menuHost.openTrack(tc.demoQueue[1], null, 0, 0)
        const menu = shell.menuHost.sheet
        verify(menu.opened)
        verify(menu.entries.every(e => e.text.indexOf("Sleep timer") < 0))
    }

    function test_sleepSheetEndOfSongCustomAndTurnOff() {
        const shell = makeShell()
        const np = openPlayer(shell)
        shell.player.startSleepTimer(10)
        const glyph = findChild(np, "nowPlayingSleep")
        tryVerify(() => glyph.visible && glyph.height > 0)
        waitForRendering(shell) // the title column places the glyph at the next frame
        const asked = spyOn(np, "sleepTimerRequested")
        mouseClick(glyph) // the glyph opens the sheet too
        compare(asked.count, 1)
        let sheet = openSleepSheet(shell)
        compare(findChild(sheet, "sleepTimerStatus").text, "Pauses in 10:00")
        verify(findChild(sheet, "sleep_off").visible)
        mouseClick(findChild(sheet, "sleep_endOfTrack"))
        compare(shell.player.sleepTimerMode, "endOfTrack")
        tryCompare(findChild(np, "nowPlayingSleepText"), "text", "End of song")

        sheet.open(glyph)
        sheet = openSleepSheet(shell)
        compare(findChild(sheet, "sleepTimerStatus").text, "Stops at the end of this song")
        // Custom: 90 minutes, 5-minute steps up to 2 hours, 15-minute steps beyond.
        compare(sheet.customMinutes, 90)
        const custom = findChild(sheet, "sleep_custom")
        compare(custom.title, "1 h 30 min")
        mouseClick(findChild(sheet, "sleepCustomMore"))
        compare(sheet.customMinutes, 95)
        for (let i = 0; i < 5; ++i)
            sheet.stepCustom(1)
        compare(sheet.customMinutes, 120)
        sheet.stepCustom(1)
        compare(sheet.customMinutes, 135)
        compare(custom.title, "2 h 15 min")
        sheet.stepCustom(-1)
        compare(sheet.customMinutes, 120)
        compare(custom.title, "2 hours")
        mouseClick(findChild(sheet, "sleepCustomLess"))
        compare(sheet.customMinutes, 115)
        verify(sheet.opened, "the steppers keep the sheet open")
        for (let i = 0; i < 40; ++i)
            sheet.stepCustom(-1)
        compare(sheet.customMinutes, 5)
        verify(!findChild(sheet, "sleepCustomLess").enabled)
        sheet.customMinutes = 45
        sheet.start(sheet.customMinutes)
        compare(shell.player.sleepTimerMode, "duration")
        compare(shell.player.sleepTimerRemaining, 45 * 60000)

        sheet.open(glyph)
        sheet = openSleepSheet(shell)
        mouseClick(findChild(sheet, "sleep_off"))
        verify(!shell.player.sleepTimerActive)
        tryVerify(() => !glyph.visible || glyph.height === 0)
    }
}
