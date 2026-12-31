import QtQuick
import QtQuick.Templates as T
import QtTest
import YtmDesktop

// The phone shell (14.5.2, 14.5.3): per-tab back stacks, Back routing (overlays, then the tab's
// stack, then Home, then leave), tab reselect, size class switching (bar vs rail), insets,
// predictive back, and the font scale at 200 % with no clipped text. Made-up content (MDemoContent
// and the fixture pages), no engine, no network.
TestCase {
    id: tc
    name: "MobileShell"
    width: 412
    height: 915
    visible: true
    when: windowShown

    Component {
        id: shellComp
        MShell {
            width: tc.width
            height: tc.height
            accountName: "Alex"
            player: MDemoPlayer { queue: [{ title: "Paper Lanterns", artistsText: "Ivy Marlowe", tint: "#7a4b9e" }, { title: "Glasshouse", artistsText: "Ottilie" }] }
        }
    }
    Component { id: spyComp; SignalSpy {} }
    function spyOn(target, signalName) { return createTemporaryObject(spyComp, tc, { target: target, signalName: signalName }) }

    // Home and Search run on the real page models: made-up fixture pages answer them (ADR-0300).
    function initTestCase() {
        verify(ytmFixtures.install({}))
    }
    function cleanupTestCase() {
        ytmFixtures.clear()
    }
    function init() {
        AppSettings.setValue("ui.motion.enabled", true)
    }
    function cleanup() {
        MobilePlatform.simulate({ reset: true })
        MOverlays.closeAll()
    }
    function makeShell(props) {
        const shell = createTemporaryObject(shellComp, tc, props || {})
        verify(shell)
        tryVerify(() => shell.currentPage !== null)
        tryVerify(() => !shell.currentPage.source || shell.currentPage.source.count > 0) // Home's cached page
        waitForRendering(shell) // positioners lay the content out on the next frame
        return shell
    }
    function pageOf(shell) { return shell.currentPage }
    function settled(shell) { tryVerify(() => !shell.currentStack.animating) }
    function sheetSettled(sheet) {
        const panel = findChild(sheet, "sheetPanel")
        tryVerify(() => Math.abs(panel.y - sheet.restY) < 1)
    }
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

    // --- Navigator alone ---
    Component { id: navComp; MNavigator {} }

    function test_navigatorKeepsAStackPerTab() {
        const nav = createTemporaryObject(navComp, tc)
        const leave = spyOn(nav, "leaveRequested")
        compare(nav.current.page, "home")
        nav.go("album", { title: "A" })
        nav.go("artist", { title: "B" })
        nav.selectTab(1, true)
        compare(nav.current.page, "search")
        nav.go("results", { query: "x" })
        nav.selectTab(0, true)
        compare(nav.current.page, "artist") // Home kept its history
        nav.selectTab(1, true)
        compare(nav.current.page, "results")
        // Back: the tab's stack, then Home, then leave.
        compare(nav.back(), "page")
        compare(nav.current.page, "search")
        compare(nav.backTarget(), "tab")
        compare(nav.back(), "tab")
        compare(nav.currentTabName, "home")
        compare(nav.current.page, "artist")
        compare(nav.back(), "page")
        compare(nav.back(), "page")
        compare(nav.current.page, "home")
        compare(nav.backTarget(), "leave")
        compare(nav.back(), "leave")
        compare(leave.count, 1)
        verify(!nav.router.canGoForward, "phones have no Forward")
    }

    function test_reselectingATabScrollsThenPops() {
        const nav = createTemporaryObject(navComp, tc)
        const top = spyOn(nav, "scrollToTopRequested")
        nav.go("album", {})
        nav.go("artist", {})
        nav.selectTab(0, false)
        compare(top.count, 1)
        compare(nav.current.page, "artist")
        nav.selectTab(0, true)
        compare(nav.current.page, "home")
        verify(!nav.canGoBack)
    }

    // --- The shell ---
    function test_shellStartsOnHomeWithBarAndMiniPlayer() {
        const shell = makeShell()
        compare(shell.sizeClass, "compact")
        verify(findChild(shell, "navBar").visible)
        verify(!findChild(shell, "navRail").visible)
        compare(pageOf(shell).title, "Home")
        compare(findChild(shell, "topBarTitle").text, "Home")
        verify(findChild(shell, "avatarButton").visible)
        verify(!findChild(shell, "topBarBack").visible)
        verify(shell.miniPlayer.visible)
        compare(PlayerUi.router, shell.navigator)
        // The page keeps its end clear of the dock.
        verify(pageOf(shell).bottomClearance >= MTokens.miniPlayerHeight + MTokens.miniPlayerInset)
    }

    function test_tabsKeepTheirPagesAndBackStacks() {
        const shell = makeShell()
        const nav = shell.navigator
        const home = pageOf(shell)
        nav.go("album", { title: "Harbour Lights" })
        settled(shell)
        compare(pageOf(shell).title, "Harbour Lights")
        compare(shell.currentStack.depth, 2)
        verify(!home.visible, "the page underneath is hidden once the push has finished")
        compare(pageOf(shell).opacity, 1)
        compare(pageOf(shell).x, 0)
        verify(findChild(shell, "topBarBack").visible)
        // Another tab, and back: the album is still there, Home's page item lives underneath.
        mouseClick(findChild(shell, "navBar_library"))
        compare(nav.currentTabName, "library")
        compare(pageOf(shell).title, "Library")
        mouseClick(findChild(shell, "navBar_home"))
        compare(pageOf(shell).title, "Harbour Lights")
        compare(shell.currentStack.belowPage, home)
        // Back pops to the same Home page item (scroll position and state kept).
        keyClick(Qt.Key_Escape)
        tryCompare(shell, "currentPage", home)
        settled(shell)
        compare(shell.currentStack.depth, 1)
        verify(home.visible)
    }

    function test_backRoutingOrder() {
        const shell = makeShell()
        const nav = shell.navigator
        const left = spyOn(MobilePlatform, "taskMovedToBack")
        mouseClick(findChild(shell, "navBar_search"))
        nav.go("results", { title: "Results" })
        settled(shell)
        // 1. An open sheet closes first.
        shell.accountSheet.open(null)
        verify(shell.accountSheet.opened)
        compare(shell.goBack(), "overlay")
        verify(!shell.accountSheet.opened)
        compare(nav.current.page, "results")
        // 2. Now Playing is an overlay too.
        shell.nowPlaying.open(null)
        verify(shell.nowPlaying.opened)
        keyClick(Qt.Key_Escape)
        verify(!shell.nowPlaying.opened)
        // 3. The tab's stack.
        keyClick(Qt.Key_Escape)
        compare(nav.current.page, "search")
        // 4. Home.
        keyClick(Qt.Key_Escape)
        compare(nav.currentTabName, "home")
        // 5. Leave: the app moves to the back (playback goes on).
        compare(left.count, 0)
        keyClick(Qt.Key_Escape)
        compare(left.count, 1)
        compare(nav.currentTabName, "home")
    }

    function test_systemBackKeyRoutesLikeEscape() {
        const shell = makeShell()
        shell.navigator.go("album", {})
        keyClick(Qt.Key_Back)
        compare(shell.navigator.current.page, "home")
    }

    function test_reselectScrollsToTopThenPops() {
        const shell = makeShell()
        const page = pageOf(shell)
        page.flickable.contentY = 300
        mouseClick(findChild(shell, "navBar_home"))
        tryCompare(page.flickable, "contentY", page.flickable.originY)
        shell.navigator.go("album", {})
        settled(shell)
        mouseClick(findChild(shell, "navBar_home"))
        compare(shell.navigator.current.page, "home")
    }

    function test_topBarTintsWhenScrolled() {
        const shell = makeShell()
        const page = pageOf(shell)
        verify(!page.scrolled)
        page.flickable.contentY = 200
        verify(page.scrolled)
        verify(findChild(shell, "topAppBar").scrolled)
    }

    function test_sizeClassSwitchesBarAndRail() {
        const shell = makeShell()
        verify(findChild(shell, "navBar").visible)
        shell.width = 700
        compare(shell.sizeClass, "medium")
        verify(findChild(shell, "navRail").visible)
        verify(!findChild(shell, "navBar").visible)
        compare(shell.sideMargin, 24)
        shell.width = 1300
        compare(shell.sizeClass, "large")
        verify(pageOf(shell).width <= MTokens.contentMaxWidth)
        // A phone in landscape (compact height) uses the rail too.
        shell.width = 915
        shell.height = 412
        verify(findChild(shell, "navRail").visible)
        shell.width = 412
        shell.height = 915
        verify(findChild(shell, "navBar").visible)
        // The rail selects tabs like the bar.
        shell.width = 700
        mouseClick(findChild(shell, "navRail_library"))
        compare(shell.navigator.currentTabName, "library")
    }

    function test_insetsComeFromThePlatform() {
        const shell = makeShell()
        MobilePlatform.simulate({ insetTop: 32, insetBottom: 48 })
        compare(shell.insetTop, 32)
        compare(shell.insetBottom, 48)
        const bar = findChild(shell, "navBar")
        compare(bar.height, MTokens.navBarHeight + 48)
        compare(bar.y + bar.height, shell.height)
        const appBar = findChild(shell, "topAppBar")
        compare(appBar.height, 32 + MTokens.topAppBarHeight)
    }

    function test_predictiveBackPreviewsAndCancels() {
        const shell = makeShell()
        shell.navigator.go("album", { title: "A" })
        settled(shell)
        const top = pageOf(shell)
        const below = shell.currentStack.belowPage
        MobilePlatform.backGestureStarted(true)
        MobilePlatform.backGestureProgressed(0.5)
        verify(top.scale < 1)
        verify(top.x > 0)
        verify(below.visible)
        MobilePlatform.backGestureCancelled()
        tryCompare(top, "scale", 1)
        tryCompare(top, "x", 0)
        tryVerify(() => !below.visible)
        compare(shell.navigator.current.page, "album")
        // Committed: the gesture ends with Back.
        MobilePlatform.backGestureStarted(false)
        MobilePlatform.backGestureProgressed(0.8)
        keyClick(Qt.Key_Back)
        tryCompare(shell, "currentPage", below)
        // On an open sheet the gesture drives the sheet.
        shell.accountSheet.open(null)
        MobilePlatform.backGestureStarted(true)
        MobilePlatform.backGestureProgressed(0.4)
        compare(shell.accountSheet.backProgress, 0.4)
        MobilePlatform.backGestureCancelled()
        compare(shell.accountSheet.backProgress, 0)
        verify(shell.accountSheet.opened)
    }

    function test_accountSheetReachesTheRestAndThemes() {
        const shell = makeShell()
        mouseClick(findChild(shell, "avatarButton"))
        verify(shell.accountSheet.opened)
        sheetSettled(shell.accountSheet)
        mouseClick(findChild(shell.accountSheet, "account_settings"))
        verify(!shell.accountSheet.opened)
        compare(shell.navigator.current.page, "settings")
        settled(shell)
        shell.accountSheet.open(null)
        sheetSettled(shell.accountSheet)
        mouseClick(findChild(shell.accountSheet, "account_themes"))
        verify(shell.themeSheet.opened)
        sheetSettled(shell.themeSheet)
        const rows = visibleItems(shell.themeSheet).filter(i => String(i.objectName).startsWith("themeRow_"))
        verify(rows.length >= 4, "four built-in themes")
        compare(rows.find(r => r.objectName === "themeRow_builtin:system"), undefined) // no dynamic colour on the desktop
    }

    function test_systemColoursThemeAppearsWithDynamicColour() {
        MobilePlatform.simulate({ apiLevel: 34, seed: "#3b6ea5", darkMode: true })
        verify(MobilePlatform.dynamicColourAvailable)
        verify(ThemeManager.themes.some(t => t.id === "builtin:system"))
        MobilePlatform.simulate({ apiLevel: 30 })
        verify(!MobilePlatform.dynamicColourAvailable)
        verify(!ThemeManager.themes.some(t => t.id === "builtin:system"), "hidden on Android 11")
    }

    function test_menusOpenAsSheets() {
        const shell = makeShell()
        const rows = visibleItems(pageOf(shell)).filter(i => i.objectName === "rowMoreButton")
        verify(rows.length > 0)
        mouseClick(rows[0])
        const sheet = shell.menuHost.sheet
        verify(sheet.opened)
        compare(sheet.headerTitle, "Paper Lanterns")
        keyClick(Qt.Key_Escape)
        verify(!sheet.opened)
        verify(rows[0].activeFocus, "focus returns to the ⋮")
    }

    function test_miniPlayerOpensNowPlayingAndDismissOffersUndo() {
        const shell = makeShell()
        mouseClick(shell.miniPlayer, 120, 32)
        verify(shell.nowPlaying.opened)
        tryCompare(shell.nowPlaying, "openness", 1)
        tryCompare(findChild(shell.nowPlaying, "nowPlayingPanel"), "y", 0) // the slide has finished
        mouseClick(findChild(shell.nowPlaying, "nowPlayingCollapse"))
        verify(!shell.nowPlaying.opened)
        shell.miniPlayer.a11yActions[4].run() // Dismiss
        verify(!shell.miniPlayer.visible)
        verify(shell.snackbar.shown)
        compare(shell.snackbar.actionText, "Undo")
        shell.snackbar.act()
        verify(shell.miniPlayer.visible)
    }

    function test_swipeRemoveOnYourPlaylistOffersUndo() {
        const shell = makeShell()
        shell.navigator.go("playlist", { title: "Mine", yours: true })
        settled(shell)
        const page = pageOf(shell)
        const list = findChild(page, "collectionList")
        const before = list.count
        verify(before > 0)
        const swipe = list.itemAtIndex(0)
        swipe.remove()
        // The row hides at once; the playlist itself waits for the Undo window (ADR-0306).
        tryVerify(() => !swipe.visible)
        compare(page.src.count, before)
        verify(shell.snackbar.shown)
        compare(shell.snackbar.actionText, "Undo")
        shell.snackbar.act()
        tryVerify(() => swipe.visible)
        compare(swipe.offset, 0)
        compare(page.src.count, before)
        compare(page.src.lastAction, "")
    }

    // --- Big fonts ---
    function test_fontScale200HasNoClippedText_data() {
        return [
            { tag: "home", go: null },
            { tag: "search", tab: 1 },
            { tag: "library", tab: 2 },
            { tag: "detail", go: ["album", { title: "A Slow Year (Live at the Old Mill)", subtitle: "Album · Benedikt Saar, Juno Reyes · 2026" }] },
            { tag: "playlist", go: ["playlist", { playlistId: "PLfxRoadTrip2026", title: "Road trip 2026" }] },
            { tag: "artist", go: ["artist", { channelId: "UCfxIvyMarlowe0000000000", title: "Ivy Marlowe" }] },
            { tag: "seeAll", go: ["browse", { browseId: "UCfxIvyMarlowe0000000000", browseParams: "fxAlbums", title: "Albums" }] },
            { tag: "settings", go: ["settings", { title: "Settings" }] },
            { tag: "account", sheet: "account" }
        ]
    }
    function test_fontScale200HasNoClippedText(data) {
        MobilePlatform.simulate({ fontScale: 2.0 })
        const shell = makeShell()
        if (data.tab)
            shell.navigator.selectTab(data.tab, true)
        if (data.go)
            shell.navigator.go(data.go[0], data.go[1])
        if (data.sheet)
            shell.accountSheet.open(null)
        settled(shell)
        waitForRendering(shell)
        let texts = 0
        for (const item of visibleItems(shell)) {
            if (!(item instanceof Text) || item.text === "")
                continue
            // Only text on screen counts (shelves scroll sideways, pages scroll down).
            const p = item.mapToItem(shell, 0, 0)
            if (p.x >= shell.width || p.y >= shell.height || p.x + item.width <= 0 || p.y + item.height <= 0)
                continue
            texts += 1
            // A delegate created in this frame may not be laid out yet: give it a moment.
            tryVerify(() => !item.truncated || item.maximumLineCount > 1 && item.lineCount === item.maximumLineCount,
                      1000, `"${item.text}" is cut off (${data.tag})`)
            tryVerify(() => item.contentHeight <= item.height + 1 || item.wrapMode !== Text.NoWrap && item.height === 0,
                      1000, `"${item.text}" is ${item.contentHeight} tall in ${item.height} (${data.tag})`)
        }
        verify(texts > 5, "checked " + texts + " texts")
        // Every tappable thing is still at least 48 dp.
        for (const item of visibleItems(shell)) {
            if (item instanceof T.AbstractButton && item.enabled && item.width > 0)
                tryVerify(() => item.width >= 47.5 && item.height >= 47.5, 1000, `${item.objectName || item.text || item} is ${item.width}x${item.height} at 200 % (${data.tag})`)
        }
    }
}
