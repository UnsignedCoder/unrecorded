import QtQuick
import QtTest
import YtmDesktop

// The phone's Library, playlist / album, artist and "See all" pages and the Add to playlist
// sheet (14.6.3, 14.6.4). They run on the shell's made-up fixtures (MLibraryFixtures, ADR-0305):
// no engine, no account, no network. Every stand-in model records what it was asked to do.
TestCase {
    id: tc
    name: "MobilePages"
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
            player: MDemoPlayer { queue: [{ title: "Paper Lanterns", artistsText: "Ivy Marlowe", tint: "#7a4b9e" }] }
        }
    }

    readonly property string ivy: "UCfxIvyMarlowe0000000000"

    function init() {
        AppSettings.setValue("ui.motion.enabled", true)
        AppSettings.setValue("library.layout", "list")
        AppSettings.setValue("library.default_tab", "playlists")
        MOffline.active = false // off Android's own connection state: these tests say what it is
    }
    function cleanup() {
        MobilePlatform.simulate({ reset: true })
        MOverlays.closeAll()
        MOffline.active = false
        MOffline.kept = () => false
        AppSettings.setValue("library.layout", "list")
    }
    function makeShell(props) {
        const shell = createTemporaryObject(shellComp, tc, props || {})
        verify(shell)
        tryVerify(() => shell.currentPage !== null)
        waitForRendering(shell)
        return shell
    }
    function settled(shell) { tryVerify(() => !shell.currentStack.animating) }
    function go(shell, page, props) {
        shell.navigator.go(page, props)
        settled(shell)
        tryVerify(() => shell.currentPage.route.page === page)
        waitForRendering(shell)
        return shell.currentPage
    }
    function library(shell) {
        shell.navigator.selectTab(2, true)
        settled(shell)
        const page = shell.currentPage
        compare(page.title, "Library")
        tryVerify(() => page.fake !== null)
        waitForRendering(shell)
        return page
    }
    function sheetSettled(sheet) {
        const panel = findChild(sheet, "sheetPanel")
        tryVerify(() => Math.abs(panel.y - sheet.restY) < 1)
    }
    /** Every item called `name` under `root`. */
    function findAll(root, name) {
        const out = []
        const walk = item => {
            if (!item)
                return
            if (item.objectName === name)
                out.push(item)
            for (let i = 0; i < item.children.length; ++i)
                walk(item.children[i])
        }
        walk(root)
        return out
    }
    /** The chip for a Library section, scrolled into view (the chips row scrolls sideways). */
    function chip(page, key) {
        const chips = findChild(page, "libraryChips")
        chips.positionViewAtIndex(page.sections.findIndex(s => s.key === key), ListView.Contain)
        waitForRendering(chips)
        const c = findChild(chips, "libraryChip_" + key)
        verify(c, key)
        return c
    }
    function actionNames(item) { return item.a11yActions.map(a => a.name) }
    function runAction(item, name) {
        const action = item.a11yActions.find(a => a.name === name)
        verify(action, `${name} in ${actionNames(item)}`)
        action.run()
    }

    // --- Library (14.6.3) ---
    function test_libraryChipsShowOneSectionAtATime() {
        const shell = makeShell()
        const page = library(shell)
        compare(page.section, "playlists")
        verify(findChild(page, "libraryDownloadsRow").visible, "Downloads is pinned in Playlists")
        compare(page.src.get(0).title, "Liked music")

        mouseClick(chip(page, "albums"))
        compare(page.section, "albums")
        verify(chip(page, "albums").checked)
        verify(!chip(page, "playlists").checked)
        tryCompare(page.src, "count", 5)
        compare(page.src.get(0).title, "Harbour Lights")
        compare(findChild(page, "libraryCount").text, "5 albums")

        // Tapping the selected chip again keeps it (one section is always shown).
        mouseClick(chip(page, "albums"))
        compare(page.section, "albums")
        verify(chip(page, "albums").checked)

        mouseClick(chip(page, "songs"))
        tryCompare(page.src, "count", 14)
        waitForRendering(page)
        verify(findChild(page, "libraryPlay").visible)
        verify(!findChild(page, "libraryLayout").visible, "songs are always rows")
        mouseClick(findChild(page, "libraryShuffle"))
        compare(page.src.lastAction, "shuffle")
    }

    function test_librarySortSheetReordersTheSection() {
        const shell = makeShell()
        const page = library(shell)
        mouseClick(findChild(page, "librarySort"))
        const sheet = findChild(page, "librarySortSheet")
        verify(sheet.opened)
        sheetSettled(sheet)
        mouseClick(findChild(sheet, "option_title"))
        verify(!sheet.opened)
        compare(page.sort, "title")
        tryCompare(page.src.get(0), "title", "Deep Focus")
        compare(findChild(page, "librarySort").text, "A to Z")
        // Albums can also sort by year; Playlists' "year" isn't offered, so it resets.
        page.section = "albums"
        verify(page.sortOptions.some(o => o.key === "year"))
        page.sort = "year"
        page.section = "playlists"
        compare(page.sort, "default")
    }

    function test_libraryGridToggleIsRemembered() {
        const shell = makeShell()
        const page = library(shell)
        verify(findChild(page, "libraryList").visible)
        mouseClick(findChild(page, "libraryLayout"))
        compare(page.layout, "grid")
        compare(AppSettings.value("library.layout"), "grid")
        const grid = findChild(page, "libraryGrid")
        verify(grid.visible)
        tryCompare(grid, "count", 5)
        verify(grid.columns >= 2)
        compare(page.flickable, grid)
        // A new Library opens the same way.
        const again = library(makeShell())
        compare(again.layout, "grid")
        verify(findChild(again, "libraryGrid").visible)
    }

    function test_libraryRowOpensThePlaylistPage() {
        const shell = makeShell()
        const page = library(shell)
        const list = findChild(page, "libraryList")
        tryVerify(() => list.itemAtIndex(1) !== null)
        mouseClick(findChild(list.itemAtIndex(1), "libraryRow_1"))
        settled(shell)
        const detail = shell.currentPage
        compare(detail.route.page, "playlist")
        compare(detail.route.props.playlistId, "PLfxRoadTrip2026")
        tryCompare(detail.src, "count", 12)
        compare(detail.title, "Road trip 2026")
    }

    function test_downloadsRemoveWaitsForUndo() {
        const shell = makeShell()
        const page = library(shell)
        const fx = shell.demo.library
        mouseClick(chip(page, "downloads"))
        compare(page.section, "downloads")
        const list = findChild(page, "libraryList")
        tryCompare(list, "count", 6)
        waitForRendering(page)
        verify(findChild(page, "libraryCount").text.startsWith("6 songs"))
        verify(findChild(page, "libraryPlay").visible)
        mouseClick(findChild(page, "libraryPlay"))
        compare(fx.lastPlay.tracks.length, 6)
        compare(fx.lastPlay.title, "Downloads")

        const row = list.itemAtIndex(0)
        const title = row.model.title
        runAction(findChild(row, "libraryRow_0"), "Remove download")
        tryVerify(() => !row.visible)
        compare(fx.downloads.length, 6, "nothing is removed before the Undo window ends")
        verify(findChild(page, "libraryCount").text.startsWith("5 songs"))
        verify(shell.snackbar.text.indexOf(title) >= 0)
        shell.snackbar.act()
        tryVerify(() => row.visible)
        compare(fx.downloads.length, 6)

        // Remove again and let it go through.
        runAction(findChild(list.itemAtIndex(0), "libraryRow_0"), "Remove download")
        tryVerify(() => page.pendingKey !== "", 3000, "the row slides away first")
        page.commitRemoval()
        tryCompare(list, "count", 5)
        compare(fx.downloads.length, 5)
        verify(!fx.downloads.some(d => d.title === title))
    }

    // --- 14.7.2: the download queue ---
    function test_downloadQueueShowsProgressAndActions() {
        const shell = makeShell()
        const page = library(shell)
        const fx = shell.demo.library
        mouseClick(chip(page, "downloads"))
        const block = findChild(page, "downloadQueue")
        verify(!block.visible, "nothing is downloading")
        fx.downloadQueue = [
            { videoId: "queueTrk001", title: "Running", artistsText: "Ann", state: "downloading", progress: 0.42 },
            { videoId: "queueTrk002", title: "Next", artistsText: "Ann", state: "queued" },
            { videoId: "queueTrk003", title: "Broken", artistsText: "Ann", state: "failed", error: "HTTP 500" }
        ]
        fx.downloadSummary = { pending: 2, failed: 1, done: 3, total: 5 }
        tryVerify(() => block.visible)
        waitForRendering(page)
        compare(findChild(page, "downloadQueueText").text, "Downloading 4 of 5")
        compare(findChild(page, "downloadQueueAction").text, "Cancel all")
        const running = findChild(page, "downloadQueueRow_0")
        compare(running.Accessible.description, "Downloading, 42 %")
        compare(findChild(running, "ringPercent").text, "42")
        compare(findChild(page, "downloadQueueRow_1").Accessible.description, "Waiting to download")
        compare(findChild(page, "downloadQueueRow_2").subtitle, "HTTP 500")
        compare(findChild(page, "downloadQueueRow_2").Accessible.description, "Download failed")
        fx.downloadSummary = { pending: 2, failed: 1, waitingForNetwork: true }
        compare(findChild(page, "downloadQueueText").text, "2 waiting for Wi-Fi")
        MOffline.active = true
        compare(findChild(page, "downloadQueueText").text, "2 waiting for a connection")
        fx.downloadQueue = [fx.downloadQueue[2]]
        fx.downloadSummary = { pending: 0, failed: 1 }
        compare(findChild(page, "downloadQueueText").text, "1 download failed")
        compare(findChild(page, "downloadQueueAction").text, "Retry all")
    }

    // --- 14.7.3: offline mode ---
    function test_offlineLibraryPutsDownloadsFirst() {
        MOffline.active = true
        const shell = makeShell()
        verify(shell.offlineBanner.visible)
        const page = library(shell)
        compare(page.sections[0].key, "downloads")
        compare(page.sections.length, 6)
        compare(page.section, "downloads")
        tryCompare(findChild(page, "libraryList"), "count", 6)
        // Back online: the usual order, and the page stays where the user looks.
        MOffline.active = false
        compare(page.sections[0].key, "playlists")
        tryVerify(() => !shell.offlineBanner.visible)
    }

    function test_offlineKeepsTheSectionTheUserPicked() {
        const shell = makeShell()
        const page = library(shell)
        mouseClick(chip(page, "albums"))
        MOffline.active = true
        shell.navigator.selectTab(0, true)
        settled(shell)
        shell.navigator.selectTab(2, true)
        settled(shell)
        compare(shell.currentPage.section, "albums")
    }

    function test_offlineDimsSongsThatArentHere() {
        const shell = makeShell()
        const page = library(shell)
        const fx = shell.demo.library
        mouseClick(chip(page, "songs"))
        tryCompare(page.src, "count", 14)
        waitForRendering(page)
        const here = page.src.get(0).videoId
        MOffline.kept = id => id === here
        MOffline.active = true
        const list = findChild(page, "libraryList")
        const first = findChild(list.itemAtIndex(0), "libraryRow_0")
        const second = findChild(list.itemAtIndex(1), "libraryRow_1")
        verify(!first.offlineBlocked)
        compare(first.contentItem.opacity, 1)
        verify(second.offlineBlocked)
        compare(second.contentItem.opacity, 0.5)
        verify(second.Accessible.description.indexOf("Not available offline") >= 0)
        page.src.lastAction = ""
        second.clicked()
        compare(page.src.lastAction, "", "a dimmed song doesn't start")
        tryVerify(() => shell.snackbar.shown)
        compare(shell.snackbar.text, "Not available offline")
        MOffline.active = false
        compare(second.contentItem.opacity, 1)
    }

    function test_libraryNewPlaylistCreatesFromTheSheet() {
        const shell = makeShell()
        const page = library(shell)
        const fx = shell.demo.library
        mouseClick(findChild(page, "libraryNewPlaylist"))
        const sheet = shell.menuHost.playlistSheet
        verify(sheet.opened)
        sheetSettled(sheet)
        compare(sheet.mode, "create")
        const create = findChild(sheet, "newPlaylistCreate")
        verify(!create.enabled, "no name yet")
        findChild(sheet, "newPlaylistName").text = "Sunday cooking"
        verify(create.enabled)
        mouseClick(create)
        verify(!sheet.opened)
        compare(fx.lastAdd.create, "Sunday cooking")
        compare(fx.lastAdd.ids.length, 0)
        verify(shell.snackbar.text.indexOf("Sunday cooking") >= 0)
    }

    // --- Playlist / album (14.6) ---
    function test_albumHeaderActionsReachTheModel() {
        const shell = makeShell()
        const page = go(shell, "album", { browseId: "MPREb_fxHarbourLights", title: "Harbour Lights" })
        tryCompare(page.src, "count", 4)
        compare(findChild(page, "collectionTitle").text, "Harbour Lights")
        verify(findChild(page, "collectionMeta").text.indexOf("Album") >= 0)
        verify(findChild(page, "collectionMeta").text.indexOf("2026") >= 0)
        verify(!findChild(page, "collectionEdit").visible, "an album can't be edited")

        mouseClick(findChild(page, "collectionPlay"))
        compare(page.src.lastAction, "play:0")
        mouseClick(findChild(page, "collectionShuffle"))
        compare(page.src.lastAction, "shuffle")
        mouseClick(findChild(page, "collectionRadio"))
        compare(page.src.lastAction, "radio")
        // Play and Shuffle sit side by side at the default font size.
        compare(findChild(page, "collectionPlay").y, findChild(page, "collectionShuffle").y)

        // Album rows are numbered and offer no edits.
        const row = findChild(findChild(page, "collectionList").itemAtIndex(1), "collectionRow_1")
        compare(row.leading, "text")
        compare(row.leadingText, "2")
        compare(actionNames(row), ["More options"])
        mouseClick(row)
        compare(page.src.lastAction, "play:1")

        // The artist line opens the artist.
        mouseClick(findChild(page, "collectionOwner"))
        settled(shell)
        compare(shell.currentPage.route.page, "artist")
        compare(shell.currentPage.channelId, ivy)
    }

    function test_titleMovesToTheBarOnceTheHeaderScrollsAway() {
        const shell = makeShell()
        const page = go(shell, "playlist", { playlistId: "PLfxRoadTrip2026", title: "Road trip 2026" })
        const bar = findChild(shell, "topAppBar")
        verify(!bar.titleShown)
        const list = findChild(page, "collectionList")
        list.contentY = list.originY + page.headerItemTitleBottom + 10
        tryVerify(() => bar.titleShown)
        compare(bar.title, "Road trip 2026")
        list.contentY = list.originY
        tryVerify(() => !bar.titleShown)
    }

    function test_ownedPlaylistEditsHaveTalkBackAlternatives() {
        const shell = makeShell()
        const page = go(shell, "playlist", { playlistId: "PLfxRoadTrip2026", title: "Road trip 2026" })
        tryCompare(page.src, "count", 12)
        verify(page.canEdit)
        const list = findChild(page, "collectionList")
        const first = page.src.get(0).title
        const second = page.src.get(1).title

        // Every edit is a row action as well as a gesture.
        tryVerify(() => list.itemAtIndex(1) !== null, 5000, "rows in view")
        const row0 = findChild(list.itemAtIndex(0), "collectionRow_0")
        compare(actionNames(row0), ["Move down", "Remove from playlist", "More options"])
        const row1 = findChild(list.itemAtIndex(1), "collectionRow_1")
        compare(actionNames(row1), ["Move up", "Move down", "Remove from playlist", "More options"])
        runAction(row0, "Move down")
        compare(page.src.lastAction, "move:0:1")
        compare(page.src.get(0).title, second)
        compare(page.src.get(1).title, first)
        verify(shell.snackbar.text.indexOf("position 2") >= 0, shell.snackbar.text)

        // Remove: hidden at once, sent when the Undo window has passed.
        waitForRendering(list)
        const swipe = list.itemAtIndex(0)
        tryVerify(() => findChild(swipe, "collectionRow_0") !== null, 3000, "row 0 after the move")
        runAction(findChild(swipe, "collectionRow_0"), "Remove from playlist")
        tryVerify(() => !swipe.visible)
        compare(page.src.count, 12)
        compare(shell.snackbar.actionText, "Undo")
        page.commitRemoval()
        tryCompare(page.src, "count", 11)
        compare(page.src.lastAction, "remove:0")
        compare(page.src.get(0).title, first)
    }

    function test_editModeShowsHandlesAndDragReorders() {
        const shell = makeShell()
        const page = go(shell, "playlist", { playlistId: "PLfxLateNight", title: "Late night" })
        tryCompare(page.src, "count", 5)
        const list = findChild(page, "collectionList")
        verify(findAll(list, "dragHandle").every(h => !h.visible), "no handles outside edit mode")
        mouseClick(findChild(page, "collectionEdit"))
        verify(page.editing)
        tryVerify(() => findAll(list, "dragHandle").some(h => h.visible))
        // Scroll the rows into view, then drag the first one down two rows.
        list.positionViewAtIndex(0, ListView.Beginning)
        waitForRendering(list)
        const handle = findChild(list.itemAtIndex(0), "dragHandle")
        verify(handle.visible)
        compare(handle.width, 48)
        const first = page.src.get(0).title
        const pitch = list.rowPitch
        mousePress(handle, 24, 24)
        for (let step = 1; step <= 10; ++step)
            mouseMove(handle, 24, 24 + step * pitch * 0.21)
        mouseRelease(handle, 24, 24 + pitch * 2.1)
        tryCompare(page.src, "lastAction", "move:0:2")
        compare(page.src.get(2).title, first)
        // Done leaves edit mode.
        mouseClick(findChild(page, "collectionEdit"))
        verify(!page.editing)
    }

    function test_renameAndPrivacyFromTheEditSheet() {
        const shell = makeShell()
        const page = go(shell, "playlist", { playlistId: "PLfxRoadTrip2026", title: "Road trip 2026" })
        mouseClick(findChild(page, "collectionEdit"))
        waitForRendering(page)
        mouseClick(findChild(page, "collectionRename"))
        const sheet = findChild(page, "playlistEditSheet")
        verify(sheet.opened)
        sheetSettled(sheet)
        const field = findChild(sheet, "playlistNameField")
        compare(field.text, "Road trip 2026")
        verify(findChild(sheet, "privacy_PRIVATE").checked)
        field.text = "   "
        verify(!findChild(sheet, "playlistEditSave").enabled, "an empty name can't be saved")
        field.text = "Road trip 2027"
        mouseClick(findChild(sheet, "privacy_PUBLIC"))
        mouseClick(findChild(sheet, "playlistEditSave"))
        verify(!sheet.opened)
        compare(page.head.title, "Road trip 2027")
        compare(page.head.privacy, "PUBLIC")
        compare(page.title, "Road trip 2027")
        verify(findChild(page, "collectionMeta").text.indexOf("Public") >= 0)
    }

    // --- Artist (14.6.4) ---
    function test_artistPageIsImmersiveUnderTheBar() {
        const shell = makeShell()
        const page = go(shell, "artist", { channelId: ivy, title: "Ivy Marlowe" })
        const bar = findChild(shell, "topAppBar")
        verify(page.immersive)
        compare(page.y, 0)
        verify(page.topClearance >= bar.height - 1)
        verify(bar.overContent)
        verify(!bar.scrolled, "the bar is clear over the picture")
        verify(!bar.titleShown)
        compare(findChild(page, "artistName").text, "Ivy Marlowe")

        const list = findChild(page, "artistList")
        list.contentY = list.originY + page.heroHeight
        tryVerify(() => page.headerCollapsed)
        verify(bar.scrolled)
        verify(bar.titleShown)
        // A plain page starts under the bar.
        shell.goBack()
        settled(shell)
        verify(shell.currentPage.y >= bar.height - 1)
        verify(!bar.overContent)
    }

    function test_artistActionsAndShelves() {
        const shell = makeShell()
        const fx = shell.demo.library
        const page = go(shell, "artist", { channelId: ivy, title: "Ivy Marlowe" })
        tryCompare(page.src, "count", 5)
        mouseClick(findChild(page, "artistPlay"))
        compare(fx.lastPlay.index, 0)
        compare(fx.lastPlay.tracks.length, 7)
        mouseClick(findChild(page, "artistRadio"))
        compare(page.src.lastAction, "radio")
        const subscribe = findChild(page, "artistSubscribe")
        compare(subscribe.text, "Subscribe")
        mouseClick(subscribe)
        compare(page.src.lastAction, "subscribe")
        compare(subscribe.text, "Subscribed")
        // Top songs: five rows; a tap plays the shelf from that song.
        tryVerify(() => findChild(page, "topSong_4") !== null)
        verify(findChild(page, "topSong_5") === null)
        mouseClick(findChild(page, "topSong_2"))
        compare(fx.lastPlay.index, 2)
        // Every shelf with a page says "See all".
        const more = findAll(page, "shelfMore").filter(b => b.visible)
        verify(more.length >= 1)
        verify(more.every(b => b.text === "See all"))
    }

    function test_seeAllOpensTheBrowsePage() {
        const shell = makeShell()
        const page = go(shell, "artist", { channelId: ivy, title: "Ivy Marlowe" })
        tryCompare(page.src, "count", 5)
        page.seeAll(page.src.get(1)) // Albums: an artist's browse page
        settled(shell)
        const all = shell.currentPage
        compare(all.route.page, "seeall")
        compare(all.route.props.browseParams, "fxAlbums")
        compare(all.title, "Albums")
        tryCompare(all.src, "count", 1)
        const grid = findChild(all, "seeAllGrid")
        tryVerify(() => grid.children.length >= 8)
        verify(all.columns >= 2)
        // Top songs' "See all" is a playlist.
        shell.goBack()
        settled(shell)
        shell.currentPage.seeAll(shell.currentPage.src.get(0))
        settled(shell)
        compare(shell.currentPage.route.page, "playlist")
        compare(shell.currentPage.route.props.playlistId, "PLfxRoadTrip2026")
    }

    // --- Add to playlist (ADR-0309) ---
    function test_addToPlaylistSheetAddsAndConfirms() {
        const shell = makeShell()
        const fx = shell.demo.library
        verify(ItemMenus.addToPlaylist(["fxPaper0001"], "Paper Lanterns"))
        const sheet = shell.menuHost.playlistSheet
        verify(sheet.opened)
        sheetSettled(sheet)
        compare(sheet.mode, "list")
        verify(findChild(sheet, "newPlaylistRow").visible)
        const list = findChild(sheet, "addToPlaylistList")
        tryCompare(list, "count", 3)
        // Not in "Gym, new" yet: added at once.
        tryVerify(() => list.itemAtIndex(2) !== null)
        compare(list.itemAtIndex(2).title, "Gym, new")
        mouseClick(list.itemAtIndex(2))
        verify(!sheet.opened)
        compare(fx.lastAdd.playlistId, "PLfxGymNew")
        compare(fx.lastAdd.ids, ["fxPaper0001"])
        compare(shell.snackbar.text, "Added to Gym, new")
        compare(shell.snackbar.actionText, "View")
        shell.snackbar.act()
        settled(shell)
        compare(shell.currentPage.route.page, "playlist")
        compare(shell.currentPage.route.props.playlistId, "PLfxGymNew")
    }

    function test_addToPlaylistAsksAboutDuplicates() {
        const shell = makeShell()
        const fx = shell.demo.library
        // Of these three, "Late night" already has Glasshouse.
        shell.menuHost.openPlaylistPicker(["fxPaper0001", "fxGlass0003", "fxSlowY0004"], "Three songs")
        const sheet = shell.menuHost.playlistSheet
        sheetSettled(sheet)
        const list = findChild(sheet, "addToPlaylistList")
        tryVerify(() => list.itemAtIndex(1) !== null)
        compare(list.itemAtIndex(1).title, "Late night")
        mouseClick(list.itemAtIndex(1)) // Late night has Glasshouse only
        compare(sheet.mode, "duplicates")
        verify(sheet.opened)
        waitForRendering(sheet)
        compare(sheet.duplicates, ["fxGlass0003"])
        verify(findChild(sheet, "duplicatesPanel").visible)
        verify(findChild(sheet, "duplicatesAddNew").visible)
        mouseClick(findChild(sheet, "duplicatesAddNew"))
        verify(!sheet.opened)
        compare(fx.lastAdd.ids, ["fxPaper0001", "fxSlowY0004"])
        compare(shell.snackbar.text, "Added 2 songs to Late night")

        // Cancel adds nothing.
        fx.lastAdd = null
        shell.menuHost.openPlaylistPicker(["fxGlass0003"], "Glasshouse")
        sheetSettled(sheet)
        tryVerify(() => list.itemAtIndex(1) !== null)
        mouseClick(list.itemAtIndex(1))
        compare(sheet.mode, "duplicates")
        verify(!findChild(sheet, "duplicatesAddNew").visible, "nothing new to add")
        sheet.resolveDuplicates("")
        compare(sheet.mode, "list")
        compare(fx.lastAdd, null)
    }

    function test_addToPlaylistNewPlaylistRow() {
        const shell = makeShell()
        const fx = shell.demo.library
        shell.menuHost.openPlaylistPicker(["fxPaper0001"], "Paper Lanterns")
        const sheet = shell.menuHost.playlistSheet
        sheetSettled(sheet)
        mouseClick(findChild(sheet, "newPlaylistRow"))
        waitForRendering(sheet)
        compare(sheet.mode, "create")
        verify(findChild(sheet, "newPlaylistForm").visible)
        findChild(sheet, "newPlaylistName").text = "Lanterns"
        sheetSettled(sheet)
        mouseClick(findChild(sheet, "newPlaylistCreate"))
        verify(!sheet.opened)
        compare(fx.lastAdd.create, "Lanterns")
        compare(fx.lastAdd.ids, ["fxPaper0001"])
        verify(shell.snackbar.text.indexOf("Lanterns") >= 0)
    }

    // --- Layout ---
    function test_landscapeKeepsHeadersInView() {
        const shell = makeShell({ width: 915, height: 412 })
        verify(shell.useRail)
        const artist = go(shell, "artist", { channelId: ivy, title: "Ivy Marlowe" })
        verify(artist.heroHeight <= artist.height * 0.6 + 1, `hero ${artist.heroHeight} in ${artist.height}`)
        const album = go(shell, "album", { browseId: "MPREb_fxHarbourLights", title: "Harbour Lights" })
        // The artwork sits beside the title, so Play is on screen without scrolling.
        const art = findChild(album, "collectionArtwork")
        const play = findChild(album, "collectionPlay")
        verify(play.mapToItem(art, 0, 0).x > 0, "Play is beside the artwork")
        verify(play.mapToItem(album, 0, play.height).y <= album.height - album.bottomClearance + 1, "Play is in view")
        shell.navigator.selectTab(2, true)
        settled(shell)
        const lib = shell.currentPage
        lib.layout = "grid"
        const grid = findChild(lib, "libraryGrid")
        verify(grid.columns >= 3, `${grid.columns} columns`)
    }

    function test_reducedMotionStopsTheParallax() {
        AppSettings.setValue("ui.motion.enabled", false)
        const shell = makeShell()
        const page = go(shell, "album", { browseId: "MPREb_fxHarbourLights", title: "Harbour Lights" })
        const list = findChild(page, "collectionList")
        const art = findChild(page, "collectionArtwork")
        const y0 = art.y
        list.contentY = list.originY + 80
        waitForRendering(list)
        compare(art.y, y0)
        compare(art.opacity, 1)
    }
}
