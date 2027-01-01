import QtQuick
import QtQuick.Templates as T
import QtTest
import YtmDesktop

// The phone components (14.5.1, 14.5.4, 14.5.5): tokens, the 48 dp touch-target rule over every
// component, sheets, the context sheet over the desktop's TrackMenu, snackbars with Undo, swipe to
// remove, pull to refresh, the mini player's gestures and their accessible twins, haptics and
// reduced motion. No engine, no network.
TestCase {
    id: tc
    name: "MobileComponents"
    width: 412
    height: 915
    visible: true
    when: windowShown

    function cleanup() {
        MobilePlatform.simulate({ reset: true })
        MOverlays.closeAll()
        AppSettings.setValue("ui.motion.enabled", true)
    }

    // --- Helpers ---
    Component { id: spyComp; SignalSpy {} }
    function spyOn(target, signalName) { return createTemporaryObject(spyComp, tc, { target: target, signalName: signalName }) }

    /** Every effectively visible item below `root` (depth first). */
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
    /** Fails for every tappable item smaller than 48 × 48 dp. */
    function checkTouchTargets(root, what) {
        let checked = 0
        for (const item of visibleItems(root)) {
            const tappable = item instanceof T.AbstractButton || item.objectName === "sheetHandle"
            if (!tappable || !item.enabled || item.width === 0)
                continue
            checked += 1
            verify(item.width >= MTokens.touchTarget - 0.5 && item.height >= MTokens.touchTarget - 0.5,
                   `${what}: ${item.objectName || item.text || item} is ${item.width} × ${item.height}`)
        }
        return checked
    }

    /**
     * A finger-speed drag: small steps over time (mouseDrag's jumps read as a fling). Positions
     * are fixed in the window (a finger doesn't move with the sheet it drags).
     */
    function slowDrag(item, x, y, dx, dy) {
        const p = item.mapToItem(tc, x, y)
        const steps = 12
        mousePress(tc, p.x, p.y)
        for (let i = 1; i <= steps; ++i) {
            mouseMove(tc, p.x + dx * i / steps, p.y + dy * i / steps)
            wait(25)
        }
        wait(120) // rest before letting go: no fling
        mouseRelease(tc, p.x + dx, p.y + dy)
    }
    /** A fast flick. */
    function fling(item, x, y, dx, dy) {
        const p = item.mapToItem(tc, x, y)
        mousePress(tc, p.x, p.y)
        for (let i = 1; i <= 4; ++i) {
            mouseMove(tc, p.x + dx * i / 4, p.y + dy * i / 4)
            wait(8)
        }
        mouseRelease(tc, p.x + dx, p.y + dy)
    }
    function near(a, b) { return Math.abs(a - b) < 1 }

    // --- Tokens ---
    function test_sizeClasses() {
        compare(MTokens.sizeClass(360), "compact")
        compare(MTokens.sizeClass(412), "compact")
        compare(MTokens.sizeClass(599), "compact")
        compare(MTokens.sizeClass(600), "medium")
        compare(MTokens.sizeClass(840), "expanded")
        compare(MTokens.sizeClass(1200), "large")
        compare(MTokens.sizeClass(1600), "extraLarge")
    }

    function test_fontScaleIsNonLinear() {
        compare(MTokens.sp(14), 14)
        MobilePlatform.simulate({ fontScale: 2.0 })
        compare(MobilePlatform.fontScale, 2.0)
        compare(MTokens.sp(14), 26) // Android 14's curve: small text doubles, big text grows less
        verify(MTokens.sp(28) < 56 && MTokens.sp(28) > 28)
        compare(MTokens.sp(100), 100 * 1)
        MobilePlatform.simulate({ fontScale: 1.5 })
        compare(MTokens.sp(14), 20)
        MobilePlatform.simulate({ fontScale: 9 })
        compare(MobilePlatform.fontScale, 3.0) // clamped
    }

    // --- The phone's font (ADR-0303) ---
    // An empty font.family is not "the default font": Qt picks the first family it finds (on
    // Windows the bitmap MS Sans Serif, which drew "Add to playlist…" with a bar for the "…").
    // The phone theme must always name a real family, and every text role must resolve to it.
    Component {
        id: fontProbeComp
        Column {
            MText { role: "body"; text: "Add to playlist\u2026" }
            MText { role: "titleSmall"; text: "\u201cQuoted\u201d \u2013 it\u2019s \u2022 \u00b7" }
            MText { role: "title"; text: "Quick picks" }
            MText { role: "label"; text: "Undo" }
            MText { role: "headline"; text: "Home" }
            MSearchField { width: 300 }
        }
    }
    function test_mobileFontIsARealFamily() {
        ytmFixtures.setMobileTheme(true)
        try {
            verify(Theme.fontFamily !== "", "the phone theme names its font")
            const probe = createTemporaryObject(fontProbeComp, tc)
            let checked = 0
            for (let i = 0; i < probe.children.length; ++i) {
                const t = probe.children[i]
                if (!(t instanceof Text))
                    continue
                compare(t.fontInfo.family, Theme.fontFamily, `role ${t.role} resolves to the theme's font`)
                verify(t.fontInfo.family !== "MS Sans Serif")
                checked += 1
            }
            compare(checked, 5)
            const input = findChild(probe, "searchInput")
            compare(input.font.family, Theme.fontFamily)
        } finally {
            ytmFixtures.setMobileTheme(false)
        }
    }

    // --- 48 dp everywhere ---
    Component {
        id: galleryComp
        Column {
            width: 412
            MListRow { width: parent.width; title: "Song"; subtitle: "Artist"; trailingText: "3:00" }
            MListRow { width: parent.width; size: "oneLine"; iconName: "settings"; title: "Settings"; showMore: false }
            MListRow { width: parent.width; size: "twoLine"; leading: "avatar"; title: "Artist"; subtitle: "Artist" }
            MCard { title: "Album"; subtitle: "Album · Artist" }
            MCard { title: "Artist"; round: true }
            Row { MChip { text: "Relax" } MChip { text: "Albums"; checkable: true } MChip { text: "Charts"; iconName: "explore" } }
            Row { MButton { text: "Play" } MButton { text: "Shuffle"; variant: "tonal" } MButton { text: "Undo"; variant: "text" } MButton { text: "More"; variant: "outlined" } }
            Row { MIconButton { iconName: "more"; text: "More" } MIconButton { iconName: "play"; variant: "filled"; text: "Play"; visualSize: 32 } }
            MSwitch { width: parent.width; text: "Haptics" }
            MSegmented { width: parent.width; name: "Quality"; model: ["Low", "Normal", "High"] }
            MMoodTile { width: 180; text: "Focus" }
            MSearchField { width: parent.width }
            MTopAppBar { width: parent.width; title: "Home"; accountName: "Alex" }
            MTopAppBar { width: parent.width; title: "Album"; showBack: true }
            MNavBar { width: parent.width; items: [{ name: "home", label: "Home", icon: "home" }, { name: "search", label: "Search", icon: "search" }, { name: "library", label: "Library", icon: "library" }] }
            MMiniPlayer { width: parent.width - 16; player: MDemoPlayer { queue: [{ title: "Song", artistsText: "Artist" }] } }
            MSessionPill { kind: "connect"; width: 200 }
        }
    }
    Component {
        id: railComp
        MNavRail { height: 600; items: [{ name: "home", label: "Home", icon: "home" }, { name: "search", label: "Search", icon: "search" }, { name: "library", label: "Library", icon: "library" }] }
    }

    function test_everyComponentHas48dpTargets_data() {
        return [{ tag: "100%", scale: 1.0 }, { tag: "200%", scale: 2.0 }]
    }
    function test_everyComponentHas48dpTargets(data) {
        MobilePlatform.simulate({ fontScale: data.scale })
        const gallery = createTemporaryObject(galleryComp, tc)
        const rail = createTemporaryObject(railComp, tc)
        waitForRendering(gallery)
        const n = checkTouchTargets(gallery, "gallery") + checkTouchTargets(rail, "rail")
        verify(n >= 25, "walked " + n + " targets")
    }

    // --- Bottom sheet ---
    Component {
        id: sheetHostComp
        Item {
            width: tc.width
            height: tc.height
            property alias sheet: sheet
            property alias opener: opener
            MButton { id: opener; text: "Open" }
            MBottomSheet {
                id: sheet
                title: "Up next"
                Repeater { model: 30; delegate: MListRow { required property int index; width: sheet.contentArea.width; title: "Row " + index } }
            }
        }
    }

    function test_sheetOpensHalfExpandsAndDismisses() {
        const host = createTemporaryObject(sheetHostComp, tc)
        const sheet = host.sheet
        const closed = spyOn(sheet, "closed")
        host.opener.forceActiveFocus()
        sheet.open(host.opener)
        verify(sheet.opened)
        compare(sheet.detent, "half")
        compare(MOverlays.top, sheet)
        const panel = findChild(sheet, "sheetPanel")
        tryVerify(() => near(panel.y, sheet.halfY))
        verify(panel.width <= MTokens.sheetMaxWidth)
        // Focus moved into the sheet.
        tryVerify(() => host.opener.activeFocus === false)
        // The handle expands, then collapses to half, then closes.
        const handle = findChild(sheet, "sheetHandle")
        mouseClick(handle)
        compare(sheet.detent, "full")
        tryVerify(() => near(panel.y, sheet.fullTop))
        mouseClick(handle)
        compare(sheet.detent, "half")
        // Back (Escape on the desktop) dismisses and focus returns to the opener.
        keyClick(Qt.Key_Escape)
        verify(!sheet.opened)
        compare(closed.count, 1)
        compare(MOverlays.count, 0)
        verify(host.opener.activeFocus)
    }

    function test_sheetDragsDownToDismissAndUpToExpand() {
        const host = createTemporaryObject(sheetHostComp, tc)
        const sheet = host.sheet
        sheet.open(null)
        const handle = findChild(sheet, "sheetHandle")
        const panel = findChild(sheet, "sheetPanel")
        tryVerify(() => near(panel.y, sheet.halfY))
        slowDrag(handle, handle.width / 2, handle.height / 2, 0, -300)
        tryCompare(sheet, "detent", "full")
        tryVerify(() => near(panel.y, sheet.fullTop))
        // A short drag down settles back.
        slowDrag(handle, handle.width / 2, handle.height / 2, 0, 40)
        compare(sheet.detent, "full")
        verify(sheet.opened)
        // A fling down from full goes to half, a long drag closes.
        fling(handle, handle.width / 2, handle.height / 2, 0, 150)
        tryCompare(sheet, "detent", "half")
        tryVerify(() => near(panel.y, sheet.halfY))
        slowDrag(handle, handle.width / 2, handle.height / 2, 0, 400)
        tryVerify(() => !sheet.opened)
    }

    function test_scrimTapDismisses() {
        const host = createTemporaryObject(sheetHostComp, tc)
        host.sheet.open(null)
        tryVerify(() => findChild(host.sheet, "sheetPanel").y < host.height)
        mouseClick(host.sheet, host.width / 2, 20)
        verify(!host.sheet.opened)
    }

    // --- Context sheet over the desktop menus ---
    QtObject {
        id: fakeRouter
        property var last: null
        function go(page, props) { last = { page: page, props: props } }
        function openCard(card) { last = { page: "open", props: card }; return true }
    }
    Component { id: menuHostComp; MMenuHost { width: tc.width; height: tc.height; router: fakeRouter } }
    readonly property var song: ({ videoId: "dQw4w9WgXcQ", title: "Song", artists: [{ id: "UCabcdefghijklmnopqrstuv", name: "Ann" }],
                                   artistsText: "Ann", albumId: "MPREb_abc", albumName: "Album", like: "none" })

    function test_contextSheetListsTheTrackMenu() {
        const host = createTemporaryObject(menuHostComp, tc)
        compare(ItemMenus.host, host)
        ItemMenus.openTrack(tc.song, null, 0, 0, { remove: () => {}, removeText: "Remove from queue" })
        const sheet = findChild(host, "contextSheet")
        verify(sheet.opened)
        compare(sheet.headerTitle, "Song")
        const texts = sheet.entries.map(e => e.text)
        for (const t of ["Play next", "Add to queue", "Start radio", "Go to album", "Go to artist", "Copy link"])
            verify(texts.indexOf(t) >= 0, t + " in " + texts)
        // Destructive entries come last.
        const last = sheet.entries[sheet.entries.length - 1]
        compare(last.text, "Remove from queue")
        verify(last.destructive)
        // Hidden entries (no picker attached in no-engine mode) stay out.
        verify(texts.every(t => t !== ""))
        // Choosing an entry closes the sheet, then runs it.
        const entry = sheet.entries.find(e => e.text === "Go to album")
        sheet.choose(entry)
        verify(!sheet.opened)
        compare(fakeRouter.last.page, "album")
        compare(fakeRouter.last.props.browseId, "MPREb_abc")
    }

    function test_contextSheetHasTouchTargetsAndBack() {
        const host = createTemporaryObject(menuHostComp, tc)
        ItemMenus.openCard({ kind: "album", title: "Album", browseId: "MPREb_abc", subtitle: "Album · Ann" }, null, 0, 0)
        const sheet = findChild(host, "contextSheet")
        verify(sheet.opened)
        verify(sheet.entries.length >= 2)
        tryVerify(() => findChild(sheet, "sheetPanel").y < tc.height - 100)
        checkTouchTargets(sheet, "context sheet")
        verify(MOverlays.closeTop())
        verify(!sheet.opened)
    }

    // --- Snackbar ---
    Component { id: snackComp; MSnackbar { width: 396 } }

    function test_snackbarUndoRunsOnce() {
        const snack = createTemporaryObject(snackComp, tc)
        let undone = 0
        snack.show("Removed Song", "Undo", () => undone++)
        verify(snack.shown)
        const action = findChild(snack, "snackbarAction")
        tryVerify(() => action.visible && findChild(snack, "snackbar").opacity === 1)
        verify(action.height >= MTokens.touchTarget)
        mouseClick(action)
        compare(undone, 1)
        verify(!snack.shown)
        snack.act()
        compare(undone, 1)
    }

    function test_snackbarTimesOutAndStaysLongerForTalkBack() {
        const snack = createTemporaryObject(snackComp, tc)
        snack.show("Saved", "", null, 50)
        verify(snack.shown)
        tryVerify(() => !snack.shown, 2000)
        // A newer one replaces the shown one; its action is dropped, not run.
        let ran = false
        snack.show("First", "Undo", () => ran = true)
        snack.show("Second")
        compare(snack.text, "Second")
        verify(!ran)
        MobilePlatform.simulate({ screenReader: true })
        snack.show("Long one")
        compare(snack.timeout, 10000)
        MobilePlatform.simulate({ screenReader: false })
        snack.show("With undo", "Undo", () => {})
        compare(snack.timeout, 5000)
        snack.show("Plain")
        compare(snack.timeout, 4000)
    }

    // --- Swipe to remove ---
    Component {
        id: swipeComp
        MSwipeRow {
            width: 412
            MListRow { width: 412; title: "Song"; subtitle: "Artist" }
        }
    }

    function test_swipeRowRemovesPastTheThreshold() {
        const row = createTemporaryObject(swipeComp, tc, { x: 0, y: 100 })
        const removed = spyOn(row, "removeRequested")
        // A short swipe springs back.
        slowDrag(row, 300, 30, -60, 0)
        tryCompare(row, "offset", 0)
        compare(removed.count, 0)
        // A long one removes; so does a short fling.
        slowDrag(row, 300, 30, -250, 0)
        tryCompare(removed, "count", 1)
        row.reset()
        compare(row.offset, 0)
        fling(row, 300, 30, -100, 0)
        tryCompare(removed, "count", 2)
        row.reset()
        // A drag from the screen edge belongs to system Back.
        slowDrag(row, 10, 30, -250, 0)
        wait(50)
        compare(removed.count, 2)
        compare(row.offset, 0)
        // The accessible twin.
        compare(row.a11yActions[0].name, "Remove")
        row.a11yActions[0].run()
        tryCompare(removed, "count", 3)
    }

    // --- Pull to refresh ---
    Component {
        id: pullComp
        Item {
            width: 412
            height: 600
            property alias list: list
            property alias refresher: refresher
            ListView { id: list; anchors.fill: parent; model: 40; delegate: MListRow { required property int index; width: 412; title: "Row " + index } }
            MPullToRefresh { id: refresher; target: list }
        }
    }

    function test_pullToRefresh() {
        const host = createTemporaryObject(pullComp, tc)
        const requested = spyOn(host.refresher, "refreshRequested")
        compare(host.list.boundsBehavior, Flickable.DragOverBounds)
        slowDrag(host.list, 200, 100, 0, 400)
        tryCompare(requested, "count", 1)
        verify(host.refresher.refreshing)
        // A second pull while refreshing does nothing.
        host.refresher.refresh()
        compare(requested.count, 1)
        host.refresher.refreshing = false
        host.refresher.a11yActions[0].run()
        compare(requested.count, 2)
    }

    // --- Mini player ---
    Component {
        id: miniComp
        MMiniPlayer {
            x: 8
            y: 700
            width: 396
            player: MDemoPlayer { queue: [{ title: "One", artistsText: "Ann", tint: "#aa3333" }, { title: "Two", artistsText: "Ben" }, { title: "Three", artistsText: "Cat" }] }
        }
    }

    function test_miniPlayerNameAndButtons() {
        const mini = createTemporaryObject(miniComp, tc)
        compare(mini.Accessible.name, "Now playing: One by Ann")
        compare(mini.height, MTokens.miniPlayerHeight)
        const play = findChild(mini, "miniPlayPause")
        mouseClick(play)
        verify(!mini.player.playing)
        compare(play.text, "Play")
        mouseClick(findChild(mini, "miniNext"))
        compare(mini.player.title, "Two")
    }

    function test_miniPlayerGestures() {
        const mini = createTemporaryObject(miniComp, tc)
        const expand = spyOn(mini, "expandRequested")
        const dismiss = spyOn(mini, "dismissRequested")
        const menu = spyOn(mini, "menuRequested")
        // Tap on the text opens Now Playing.
        mouseClick(mini, 120, 32)
        compare(expand.count, 1)
        // Swipe left: next; right: previous.
        slowDrag(mini, 250, 32, -200, 0)
        tryCompare(mini.player, "skips", 1)
        slowDrag(mini, 100, 32, 200, 0)
        tryCompare(mini.player, "skips", 0)
        // A short swipe springs back without skipping.
        slowDrag(mini, 200, 32, -50, 0)
        tryCompare(findChild(mini, "miniPlayerTrack"), "x", 0)
        compare(mini.player.skips, 0)
        // Swipe up: open.
        slowDrag(mini, 120, 32, 0, -400)
        tryCompare(expand, "count", 2)
        compare(mini.expandDrag, 0)
        // Swipe down while playing: nothing; while paused: dismiss.
        slowDrag(mini, 120, 32, 0, 120)
        compare(dismiss.count, 0)
        mini.player.playing = false
        slowDrag(mini, 120, 32, 0, 120)
        tryCompare(dismiss, "count", 1)
        // Long-press: the track's sheet (once the card has settled back).
        tryCompare(findChild(mini, "miniPlayerCard"), "y", 0)
        mousePress(mini, 120, 32)
        tryCompare(menu, "count", 1, 3000)
        mouseRelease(mini, 120, 32)
    }

    function test_miniPlayerAccessibleActions() {
        const mini = createTemporaryObject(miniComp, tc)
        const names = mini.a11yActions.map(a => a.name)
        compare(names, ["Pause", "Next", "Previous", "Open queue", "Dismiss"])
        mini.a11yActions[1].run()
        compare(mini.player.title, "Two")
        mini.a11yActions[2].run()
        compare(mini.player.title, "One")
        const queue = spyOn(mini, "queueRequested")
        mini.a11yActions[3].run()
        compare(queue.count, 1)
        mini.a11yActions[0].run()
        verify(!mini.player.playing)
        compare(mini.a11yActions[0].name, "Play")
    }

    // --- Rows and cards ---
    Component { id: rowComp; MListRow { width: 412; title: "Song"; subtitle: "Ann"; kindLabel: "Song"; trailingText: "3:00" } }
    Component { id: cardComp; MCard { title: "Album"; subtitle: "Album · Ann"; kindLabel: "Album" } }

    function test_rowAndCardSpeakAsOneNodeAndOfferMore() {
        const row = createTemporaryObject(rowComp, tc)
        compare(row.Accessible.name, "Song, Song, Ann, 3:00")
        compare(row.height, MTokens.rowSong)
        const more = spyOn(row, "moreRequested")
        mouseClick(findChild(row, "rowMoreButton"))
        compare(more.count, 1)
        row.a11yActions[0].run()
        compare(more.count, 2)
        const card = createTemporaryObject(cardComp, tc, { y: 100 })
        compare(card.Accessible.name, "Album, Album, Album · Ann")
        compare(card.a11yActions.map(a => a.name), ["Open", "Play", "More options"])
    }

    // --- Haptics ---
    // --- 14.7.2: the download ring ---
    Component { id: ringComp; MDownloadRing {} }
    Component { id: songRowComp; MListRow { width: 412; title: "Paper Lanterns"; trackId: "fixtureTrk1" } }
    function test_downloadRingStates() {
        const ring = createTemporaryObject(ringComp, tc)
        verify(!ring.visible)
        compare(ring.implicitWidth, 0)
        const spy = spyOn(ring, "retryRequested")
        ring.status = "queued"
        compare(ring.spoken, "Waiting to download")
        ring.status = "downloading"
        ring.progress = 0.999
        compare(ring.spoken, "Downloading, 99 %", "100 only when it is there")
        waitForRendering(ring)
        mouseClick(ring)
        compare(spy.count, 0)
        ring.status = "downloaded"
        compare(ring.spoken, "Downloaded")
        ring.status = "failed"
        compare(ring.spoken, "Download failed")
        compare(ring.implicitWidth, MTokens.touchTarget)
        ring.width = ring.implicitWidth
        ring.height = ring.implicitHeight
        mouseClick(ring)
        compare(spy.count, 1)
    }
    function test_songRowSpeaksItsDownloadAndTapsActivate() {
        const row = createTemporaryObject(songRowComp, tc)
        const spy = spyOn(row, "activated")
        compare(row.Accessible.description, "")
        verify(!findChild(row, "rowDownload").active)
        row.download = { state: "downloading", progress: 0.5 }
        compare(row.Accessible.description, "Downloading, 50 %")
        row.clicked()
        compare(spy.count, MOffline.active ? 0 : 1)
    }

    function test_longPressHapticAndScreenReaderSilence() {
        const row = createTemporaryObject(rowComp, tc)
        const before = MobilePlatform.hapticCount
        mousePress(row, 100, 30)
        tryVerify(() => MobilePlatform.hapticCount === before + 1, 3000)
        mouseRelease(row, 100, 30)
        compare(MobilePlatform.lastHaptic, "longPress")
        // Off when the user turned it off, and under TalkBack (it has its own feedback).
        MobilePlatform.hapticsEnabled = false
        verify(!MobilePlatform.haptic("confirm"))
        MobilePlatform.hapticsEnabled = true
        verify(MobilePlatform.haptic("confirm"))
        MobilePlatform.simulate({ screenReader: true })
        verify(!MobilePlatform.haptic("confirm"))
    }

    // --- Reduced motion ---
    function test_systemAnimatorScaleZeroTurnsMotionOff() {
        verify(Theme.motion.normal > 0)
        MobilePlatform.simulate({ animatorScale: 0 })
        verify(!Theme.animationsEnabled)
        compare(Theme.motion.normal, 0)
        compare(Theme.motion.page, 0)
        // A sheet opens without an animation.
        const host = createTemporaryObject(sheetHostComp, tc)
        host.sheet.open(null)
        compare(findChild(host.sheet, "sheetPanel").y, host.sheet.halfY)
        MobilePlatform.simulate({ animatorScale: 0.5 })
        verify(Theme.animationsEnabled)
        verify(Theme.motion.normal > 0)
    }

    // --- Switch and segmented ---
    Component { id: switchComp; MSwitch { width: 412; text: "Haptics" } }
    Component { id: segComp; MSegmented { width: 396; name: "Quality"; model: ["Low", "Normal", "High"] } }

    function test_switchAndSegmented() {
        const sw = createTemporaryObject(switchComp, tc)
        mouseClick(sw, 100, sw.height / 2)
        verify(sw.checked)
        compare(MobilePlatform.lastHaptic, "toggleOn")
        const seg = createTemporaryObject(segComp, tc, { y: 200 })
        const activated = spyOn(seg, "activated")
        mouseClick(seg, seg.width * 5 / 6, seg.height / 2)
        compare(activated.count, 1)
        compare(activated.signalArguments[0][0], 2)
    }
}
