import QtQuick
import QtQuick.Templates as T
import QtTest
import YtmDesktop

// The phone's Home and Search pages (14.6.1, 14.6.2) over the real page models, fed by made-up
// fixture pages (tests/fixtures/mobile/pages.json, ADR-0300): cached-first loading, skeletons,
// pull to refresh, mood chips, Quick picks paging, continuations, errors and Try again; the search
// field's keyboard behaviour (debounced live results, Enter, the X, Back), suggestions, recent
// searches with Undo, filter chips and Show all, no results, Explore and Charts. No engine, no
// network.
TestCase {
    id: tc
    name: "MobileHomeSearch"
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
            player: MDemoPlayer {}
        }
    }
    Component { id: spyComp; SignalSpy {} }
    function spyOn(target, signalName) { return createTemporaryObject(spyComp, tc, { target: target, signalName: signalName }) }

    function initTestCase() {
        verify(ytmFixtures.install({}), "the fixture pages load")
    }
    function cleanupTestCase() {
        ytmFixtures.clear()
    }
    function init() {
        ytmFixtures.install({})
        AppSettings.setValue("ui.motion.enabled", true)
    }
    function cleanup() {
        MobilePlatform.simulate({ reset: true })
        MOverlays.closeAll()
        AppSettings.setValue("ui.motion.enabled", true)
    }

    function makeShell(props) {
        const shell = createTemporaryObject(shellComp, tc, props || {})
        verify(shell)
        tryVerify(() => shell.currentPage !== null)
        return shell
    }
    function settled(shell) { tryVerify(() => !shell.currentStack.animating) }
    function loaded(model) { tryVerify(() => !model.loading && model.count > 0, 5000) }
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
    function visibleNamed(root, name) { return visibleItems(root).filter(i => i.objectName === name) }
    /** The Search tab, with no recent searches. */
    function openSearch(shell) {
        shell.navigator.selectTab(1, true)
        const page = shell.currentPage
        compare(page.title, "Search")
        page.suggestions.clearRecent()
        return page
    }
    function typeText(text) {
        for (const ch of text)
            keyClick(ch)
    }

    // --- Home ---
    function test_homeShowsTheCachedPageAtOnce() {
        ytmFixtures.install({ delayMs: 3000 }) // the network is slow; the cache isn't
        const shell = makeShell()
        const home = shell.currentPage
        compare(home.title, "Home")
        tryVerify(() => home.source.count > 0, 1000)
        verify(home.source.fromCache)
        verify(!home.view.showingSkeleton, "no skeleton over a page we have")
        compare(home.source.itemsAt(0) !== null, true)
        // The mood chips come with the page.
        const chips = findChild(home, "homeChips")
        tryVerify(() => chips.count === 8)
    }

    function test_homeColdStartShowsASkeletonThenShelves() {
        ytmFixtures.install({ cached: [] })
        const shell = makeShell()
        const home = shell.currentPage
        verify(home.view.showingSkeleton)
        verify(findChild(home, "shelfSkeleton").visible)
        loaded(home.source)
        verify(!findChild(home, "shelfSkeleton").visible)
        const picks = findChild(home, "quickPicks")
        tryVerify(() => picks.visible)
        compare(picks.title, "Quick picks")
    }

    function test_moodChipsFilterHomeInPlace() {
        const shell = makeShell()
        const home = shell.currentPage
        loaded(home.source)
        const chips = findChild(home, "homeChips")
        tryVerify(() => chips.count === 8)
        const relax = chips.itemAtIndex(0)
        compare(relax.text, "Relax")
        mouseClick(relax)
        compare(home.selectedChip, "Relax")
        compare(home.source.browseParams, "pvchip-relax")
        compare(shell.navigator.current.page, "home", "a chip filters in place: no new page")
        verify(relax.checked)
        tryVerify(() => !home.source.loading && home.source.count > 0 && findChild(home, "shelfTitle").text !== "Quick picks", 5000)
        // A second tap clears the filter.
        mouseClick(chips.itemAtIndex(0))
        compare(home.selectedChip, "")
        compare(home.source.browseParams, "")
        verify(!chips.itemAtIndex(0).checked)
    }

    function test_pullToRefreshAndItsTalkBackAction() {
        const shell = makeShell()
        const home = shell.currentPage
        loaded(home.source)
        tryVerify(() => !home.source.refreshing)
        const before = ytmFixtures.requestCount()
        const refresh = home.a11yActions.find(a => a.name === "Refresh")
        verify(refresh, "a named alternative to the pull")
        refresh.run()
        tryVerify(() => ytmFixtures.requestCount() > before)
        tryVerify(() => !home.view.refresher.refreshing, 5000)
        verify(home.source.count > 0, "the shelves stay up while refreshing")
    }

    function test_quickPicksPageAndPlay() {
        const shell = makeShell()
        const home = shell.currentPage
        loaded(home.source)
        const picks = findChild(home, "quickPicks")
        tryVerify(() => picks.visible)
        compare(picks.pageCount, 4) // 16 songs, 4 rows a column
        verify(picks.columnWidth < home.width - home.sideMargin, "the next column peeks in")
        compare(picks.currentPage, 0)
        picks.a11yActions.find(a => a.name === "Next page").run()
        tryCompare(picks, "currentPage", 1)
        picks.a11yActions.find(a => a.name === "Previous page").run()
        tryCompare(picks, "currentPage", 0)
        // A row plays the shelf from that song.
        const rows = visibleItems(picks).filter(i => i instanceof MListRow)
        verify(rows.length >= 4)
        mouseClick(rows[1], 60, rows[1].height / 2)
        compare(shell.player.queue.length, 16)
        compare(shell.player.index, 1)
        compare(shell.player.title, rows[1].title)
        compare(shell.player.lastContext, "Quick picks")
        verify(shell.miniPlayer.visible)
    }

    function test_moreShelvesLoadNearTheEnd() {
        const shell = makeShell()
        const home = shell.currentPage
        loaded(home.source)
        verify(home.source.count >= 5)
        const list = home.flickable
        tryVerify(() => {
            list.positionViewAtEnd()
            return home.source.count === 8 // the five first shelves and three more
        }, 5000)
    }

    function test_failedFirstLoadOffersTryAgain() {
        ytmFixtures.install({ cached: [], fail: ["browse:FEmusic_home"] })
        const shell = makeShell()
        const home = shell.currentPage
        const error = findChild(home, "shelfError")
        tryVerify(() => error.visible, 5000)
        verify(home.source.error !== "")
        ytmFixtures.install({ cached: [] }) // back online
        // The error state slides and fades in: tap Try again once it has stopped moving.
        const retry = findChild(home, "shelfRetry")
        let last = ""
        tryVerify(() => { const p = retry.mapToItem(shell, 0, 0); const k = `${p.x},${p.y},${error.opacity}`; const still = k === last; last = k; return still && error.opacity === 1 }, 3000)
        mouseClick(retry)
        loaded(home.source)
        verify(!error.visible)
    }

    // --- Search: the empty page ---
    function test_emptySearchShowsRecentSearchesThenExplore() {
        const shell = makeShell()
        const page = openSearch(shell)
        verify(!findChild(page, "recentSearches").visible, "no recent searches, no heading")
        page.suggestions.addRecent("night bus home")
        page.suggestions.addRecent("ivy marlowe")
        tryVerify(() => findChild(page, "recentSearches").visible)
        waitForRendering(page)
        const rows = visibleNamed(page, "recentRow")
        compare(rows.length, 2)
        compare(rows[0].modelData, "ivy marlowe") // newest first
        // Explore below them: the entry chips, then the shelves.
        loaded(page.explore)
        verify(findChild(page, "exploreHeading").visible)
        verify(page.exploreView.visible)
        verify(!page.resultsView.visible)
        const entries = visibleItems(page.exploreView).filter(i => i instanceof MChip).map(c => c.text)
        verify(entries.indexOf("Charts") >= 0, entries.join(", "))
        // Tapping a recent search runs it.
        mouseClick(rows[1], 60, rows[1].height / 2)
        compare(page.query, "night bus home")
        compare(page.field.text, "night bus home")
        verify(page.resultsView.visible)
    }

    function test_recentSearchRemoveAndUndo() {
        const shell = makeShell()
        const page = openSearch(shell)
        for (const q of ["a slow year", "copper sun", "harbour lights"])
            page.suggestions.addRecent(q)
        tryCompare(page.suggestions, "recent", ["harbour lights", "copper sun", "a slow year"])
        waitForRendering(page) // the rows are laid out on the next frame
        // The X on a row (a 48 dp button; swiping does the same).
        const rows = visibleNamed(page, "recentRow")
        const x = findChild(rows[1], "recentRemove")
        verify(x.width >= 47.5 && x.height >= 47.5)
        mouseClick(x)
        tryCompare(page.suggestions, "recent", ["harbour lights", "a slow year"])
        verify(shell.snackbar.shown)
        compare(shell.snackbar.actionText, "Undo")
        shell.snackbar.act()
        compare(page.suggestions.recent, ["harbour lights", "copper sun", "a slow year"], "Undo puts it back in its place")
        waitForRendering(page)
        // TalkBack: the row's named action.
        const first = visibleNamed(page, "recentRow")[0]
        compare(first.a11yActions[0].name, "Remove from recent searches")
        first.a11yActions[0].run()
        tryCompare(page.suggestions, "recent", ["copper sun", "a slow year"])
        // Clear all, and Undo.
        waitForRendering(page)
        const list = page.exploreView.list
        tryVerify(() => list.atYBeginning, 1000, "still at the top after a recent search went")
        mouseClick(findChild(page, "recentClearAll"))
        compare(page.suggestions.recent.length, 0)
        tryVerify(() => !findChild(page, "recentSearches").visible)
        shell.snackbar.act()
        compare(page.suggestions.recent, ["copper sun", "a slow year"])
    }

    // --- Search: the keyboard ---
    function test_typingShowsSuggestionsAndDebouncedLiveResults() {
        const shell = makeShell()
        const page = openSearch(shell)
        page.liveDelay = 400
        const queries = spyOn(page, "queryChanged")
        mouseClick(page.field)
        verify(page.field.editing)
        typeText("ivy")
        compare(page.field.displayText, "ivy")
        verify(page.suggesting)
        compare(page.query, "", "nothing searched while the keys are still coming")
        tryVerify(() => visibleNamed(page, "suggestionRow").length > 0, 3000)
        verify(visibleNamed(page, "suggestionRow").every(r => r.title.toLowerCase().indexOf("ivy") >= 0))
        // The pause: one search for the whole word, not one per key.
        tryCompare(page, "query", "ivy", 3000)
        compare(queries.count, 1)
        loaded(page.results)
        verify(page.field.editing, "live results leave the keyboard up")
        compare(page.suggestions.recent.length, 0, "only submitted searches are remembered")
        // More typing: the results follow after the next pause.
        typeText(" m")
        compare(page.query, "ivy")
        tryCompare(page, "query", "ivy m", 3000)
        compare(queries.count, 2)
    }

    function test_enterSearchesRemembersAndHidesTheKeyboard() {
        const shell = makeShell()
        const page = openSearch(shell)
        mouseClick(page.field)
        typeText("ivy marlowe")
        keyClick(Qt.Key_Return)
        compare(page.query, "ivy marlowe")
        verify(!page.field.editing, "the keyboard goes away for the results")
        verify(!page.suggesting)
        loaded(page.results)
        // Filter chips: All and the kinds YouTube Music offers.
        const chips = findChild(page, "searchChips")
        tryVerify(() => chips.visible && chips.count === 6)
        compare(chips.itemAtIndex(0).text, "All")
        verify(chips.itemAtIndex(0).checked)
        // The top result.
        tryVerify(() => findChild(page, "topResult").visible)
        compare(page.results.topResult.kind, "artist")
        // Remembered (the list shows everything again once the field is empty).
        page.clear()
        compare(page.suggestions.recent[0], "ivy marlowe")
    }

    function test_clearButtonEmptiesTheFieldAndKeepsTheKeyboard() {
        const shell = makeShell()
        const page = openSearch(shell)
        page.submit("copper sun")
        loaded(page.results)
        const clear = findChild(page.field, "searchClear")
        verify(clear.visible)
        mouseClick(clear)
        compare(page.field.text, "")
        compare(page.query, "")
        verify(page.field.editing, "ready for the next search")
        verify(!clear.visible)
        verify(page.exploreView.visible)
        verify(!page.resultsView.visible)
    }

    function test_backClearsTheSearchBeforeLeaving() {
        const shell = makeShell()
        const page = openSearch(shell)
        page.submit("copper sun")
        compare(shell.goBack(), "page")
        compare(page.query, "")
        compare(page.field.text, "")
        compare(shell.navigator.currentTabName, "search")
        compare(shell.goBack(), "tab")
        compare(shell.navigator.currentTabName, "home")
    }

    function test_scrollingTheResultsHidesTheKeyboard() {
        const shell = makeShell()
        const page = openSearch(shell)
        page.liveDelay = 100
        mouseClick(page.field)
        typeText("the")
        tryCompare(page, "query", "the", 3000)
        loaded(page.results)
        verify(page.field.editing)
        const list = page.resultsView.list
        tryVerify(() => list.contentHeight > list.height)
        mouseDrag(list, list.width / 2, list.height * 0.7, 0, -list.height * 0.4)
        tryVerify(() => !page.field.editing)
        compare(page.query, "the", "the results stay")
    }

    // --- Search: results ---
    function test_filterChipsAndShowAll() {
        const shell = makeShell()
        const page = openSearch(shell)
        page.submit("static")
        loaded(page.results)
        compare(page.resultsView.mode, "results")
        // The song shelf shows four rows and "Show all", which picks the Songs chip.
        const more = visibleNamed(page.resultsView, "shelfMore").find(b => b.text === "Show all")
        verify(more, "a song shelf with more than four songs offers Show all")
        mouseClick(more)
        compare(page.activeChip, "Songs")
        compare(page.resultsView.mode, "filtered")
        tryVerify(() => !page.results.loading && page.results.count === 1, 5000)
        verify(!findChild(page, "topResult").visible, "no top result in a filtered list")
        const chips = findChild(page, "searchChips")
        verify(chips.itemAtIndex(1).checked)
        // All again.
        mouseClick(chips.itemAtIndex(0))
        compare(page.activeChip, "")
        tryVerify(() => !page.results.loading && page.results.count > 1, 5000)
    }

    function test_noResultsSaysSo() {
        const shell = makeShell()
        const page = openSearch(shell)
        page.submit("qwxz")
        const none = findChild(page, "noResults")
        tryVerify(() => none.visible, 5000)
        verify(!findChild(page, "searchChips").visible)
    }

    function test_aSongResultPlays() {
        const shell = makeShell()
        const page = openSearch(shell)
        page.submit("copper sun")
        loaded(page.results)
        const songs = visibleItems(page.resultsView).filter(i => i instanceof MListRow && i.kindLabel === "Song")
        verify(songs.length > 0)
        mouseClick(songs[0], 60, songs[0].height / 2)
        compare(shell.player.title, songs[0].title)
        compare(shell.player.lastContext, "Search: copper sun")
    }

    function test_routeQueryRunsTheSearch() {
        const shell = makeShell()
        shell.navigator.selectTab(1, true)
        shell.navigator.go("search", { query: "harbour lights" })
        settled(shell)
        compare(shell.currentPage.query, "harbour lights")
        compare(shell.currentPage.field.text, "harbour lights")
    }

    // --- Explore, moods and charts ---
    function test_chartsPageAndCountryPicker() {
        const shell = makeShell()
        const page = openSearch(shell)
        loaded(page.explore)
        const charts = visibleItems(page.exploreView).find(i => i instanceof MChip && i.text === "Charts")
        mouseClick(charts)
        settled(shell)
        const chartsPage = shell.currentPage
        compare(shell.navigator.current.page, "charts")
        compare(chartsPage.title, "Charts")
        loaded(chartsPage.source)
        const country = findChild(chartsPage, "chartsCountry")
        tryCompare(country, "text", "Global")
        mouseClick(country)
        const sheet = chartsPage.countrySheet
        verify(sheet.opened)
        const panel = findChild(sheet, "sheetPanel")
        tryVerify(() => Math.abs(panel.y - sheet.restY) < 1) // the sheet has slid up
        waitForRendering(sheet)
        const germany = visibleItems(sheet).find(i => i instanceof MListRow && i.title === "Germany")
        verify(germany)
        mouseClick(germany)
        verify(!sheet.opened)
        compare(chartsPage.source.country, "DE")
        tryCompare(country, "text", "Germany", 5000)
        loaded(chartsPage.source)
    }

    function test_moodsPageOpensAMood() {
        const shell = makeShell()
        openSearch(shell)
        shell.navigator.go("browse", { browseId: "FEmusic_moods_and_genres", title: "Moods & genres" })
        settled(shell)
        const page = shell.currentPage
        compare(page.title, "Moods & genres")
        loaded(page.source)
        const tiles = visibleItems(page).filter(i => i instanceof MMoodTile)
        verify(tiles.length >= 4)
        verify(tiles[0].width >= 140, "two columns on a phone")
        mouseClick(tiles[0])
        settled(shell)
        compare(shell.navigator.current.page, "browse")
        compare(shell.navigator.current.props.browseParams, "pvmood-0")
    }

    // --- Size, landscape, motion ---
    function test_landscapeUsesTheRailAndWiderColumns() {
        const shell = makeShell({ width: 915, height: 412 })
        verify(findChild(shell, "navRail").visible)
        const home = shell.currentPage
        loaded(home.source)
        const picks = findChild(home, "quickPicks")
        tryVerify(() => picks.visible)
        compare(picks.columnWidth, picks.maxColumnWidth, "columns stop growing at 440 dp")
        verify(picks.columnWidth + picks.spacing + picks.sideMargin < picks.width, "the next column shows beside it")
    }

    function test_reducedMotionMakesShelfChangesInstant() {
        MobilePlatform.simulate({ animatorScale: 0 })
        compare(Theme.motion.list, 0)
        const shell = makeShell()
        const home = shell.currentPage
        loaded(home.source)
        // A chip swaps the shelves: they are in place, fully shown, the moment the page arrives.
        home.selectChip(home.source.chips[0])
        tryVerify(() => !home.source.loading && !home.source.replacing, 5000)
        const first = home.flickable.itemAtIndex(0)
        compare(first.opacity, 1)
        compare(first.scale, 1)
    }

    // --- Big fonts ---
    function test_fontScale200HasNoClippedText_data() {
        return [
            { tag: "home" },
            { tag: "search-empty", search: "" },
            { tag: "search-results", search: "ivy marlowe" },
            { tag: "search-filtered", search: "ivy marlowe", chip: ["Songs", "pvsearch-songs"] },
            { tag: "charts", go: ["charts", {}] }
        ]
    }
    function test_fontScale200HasNoClippedText(data) {
        MobilePlatform.simulate({ fontScale: 2.0 })
        const shell = makeShell()
        let page = shell.currentPage
        if (data.search !== undefined) {
            page = openSearch(shell)
            page.suggestions.addRecent("a slow year (live at the old mill)")
            if (data.search !== "")
                page.submit(data.search)
            if (data.chip)
                page.filterBy(data.chip[0], data.chip[1])
            loaded(data.search !== "" ? page.results : page.explore)
        } else if (data.go) {
            shell.navigator.go(data.go[0], data.go[1])
            settled(shell)
            page = shell.currentPage
        }
        loaded(page.source || page.explore)
        settled(shell)
        waitForRendering(shell)
        let texts = 0
        for (const item of visibleItems(shell)) {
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
        verify(texts > 5, "checked " + texts + " texts")
        for (const item of visibleItems(shell)) {
            if (item instanceof T.AbstractButton && item.enabled && item.width > 0)
                verify(item.width >= 47.5 && item.height >= 47.5, `${item.objectName || item.text} at 200 % (${data.tag})`)
        }
    }

    // --- Accessibility ---
    function test_pagesHaveNamesHeadingsAndActions() {
        const shell = makeShell()
        const home = shell.currentPage
        loaded(home.source)
        compare(home.Accessible.role, Accessible.Pane)
        compare(home.Accessible.name, "Home")
        const heading = findChild(home, "shelfTitle")
        compare(heading.Accessible.role, Accessible.Heading)
        verify(!heading.Accessible.ignored)
        const page = openSearch(shell)
        compare(page.field.Accessible.role, Accessible.EditableText)
        compare(page.field.Accessible.name, "Search")
        compare(findChild(page.field, "searchClear").text, "Clear search")
    }
}
