import QtQuick
import QtTest
import YtmDesktop

// Library, search and history UI (7.6, 7.9, 7.10) in no-engine mode: the signed-out states,
// the scope toggle, and the suggestions dropdown's recent searches and keyboard handling.
TestCase {
    id: tc
    name: "SearchLibraryHistory"
    width: 1100
    height: 760
    visible: true
    when: windowShown

    Router { id: router }

    Component { id: libraryComp; LibraryPage { width: 1000; height: 700; router: router } }
    Component { id: historyComp; HistoryPage { width: 1000; height: 700; router: router } }
    Component { id: searchComp; SearchPage { width: 1000; height: 700; router: router; query: "daft punk"; scope: "library" } }
    Component { id: segmentedComp; SegmentedControl { model: ["YouTube Music", "Your library"] } }
    Component { id: ytmSearchComp; SearchPage { width: 1000; height: 700; router: router; query: "daft punk"; scope: "ytm" } }
    Component { id: threeWayComp; SegmentedControl { model: ["Fast", "Normal", "Relaxed"] } }
    // Pages are built by an asynchronous Loader (AppShell, ADR-0039): the Repeater's delegates
    // are incubated over several frames, after its count already says they exist.
    Component {
        id: asyncComp
        Loader {
            property int start: 0
            asynchronous: true
            sourceComponent: Component { SegmentedControl { model: ["YouTube Music", "Your library", "Third"] } }
            onLoaded: item.currentIndex = start
        }
    }
    Component {
        id: asyncSearchComp
        Loader {
            asynchronous: true
            width: 1000; height: 700
            sourceComponent: Component { SearchPage { width: 1000; height: 700; router: router; query: "daft punk"; scope: "ytm" } }
        }
    }
    Component { id: emptyComp; EmptyState { title: "Nothing"; actionText: "Do it" } }
    Component {
        id: dropdownComp
        Item {
            id: host
            width: 600
            height: 500
            property alias field: f
            property alias popup: p
            property alias model: m
            property var picks: []
            SearchField { id: f; x: 20; y: 10; width: 400 }
            SearchSuggestionsModel { id: m; debounceMs: 10 }
            SearchSuggestions { id: p; field: f; suggestModel: m; onPicked: (t) => host.picks.push(t) }
        }
    }

    function findByName(item, name) {
        if (!item) return null
        if (item.objectName === name) return item
        const kids = item.children || []
        for (let i = 0; i < kids.length; ++i) {
            const hit = findByName(kids[i], name)
            if (hit) return hit
        }
        return null
    }

    function test_libraryShowsADesignedSignedOutState() {
        const page = createTemporaryObject(libraryComp, tc)
        verify(!EngineBridge.signedIn)
        verify(page.signedOut)
        const state = findByName(page, "librarySignedOut")
        verify(state)
        verify(state.visible)
        compare(state.actionText, "Sign in")
        verify(!findByName(page, "libraryEmpty").visible) // not "nothing synced": signed out is its own state
    }

    function test_librarySortOptionsFollowTheTab() {
        const page = createTemporaryObject(libraryComp, tc)
        compare(page.section, "playlists")
        verify(page.sortOptions.length === 3)
        findByName(page, "libraryTabs").currentIndex = 1
        compare(page.section, "songs")
        verify(page.sortOptions.some(o => o[0] === "artist"))
    }

    // Main.qml builds pages through an asynchronous Loader (ADR-0039): the tab buttons are then
    // incubated over several frames, in whatever order they finish.
    Component {
        id: asyncLibraryComp
        Loader {
            width: 1000
            height: 700
            asynchronous: true
            sourceComponent: libraryComp
        }
    }

    // Asynchronous incubation advances on rendered frames; grabbing one keeps it going while
    // nothing on screen animates (a busy or covered desktop otherwise starves it).
    function built(loader) {
        grabImage(tc)
        return loader.status === Loader.Ready
    }

    function test_libraryOpensOnPlaylistsWhenBuiltAsynchronously() {
        for (let round = 0; round < 5; ++round) {
            const loader = createTemporaryObject(asyncLibraryComp, tc)
            tryVerify(() => built(loader), 30000)
            const tabs = findByName(loader.item, "libraryTabs")
            verify(tabs)
            wait(50) // let late incubations and the ListView settle
            compare(tabs.count, 5)
            compare(tabs.currentIndex, 0, "round " + round)
            compare(loader.item.section, "playlists")
            compare(tabs.itemAt(0).checked, true)
            compare(tabs.contentItem.highlightItem.x, tabs.itemAt(0).x) // the underline starts under it, no slide
            loader.destroy()
        }
    }

    // Settings > General > "Library opens on" (library.default_tab), built both ways.
    function test_libraryOpensOnTheConfiguredTab() {
        try {
            const tabsBySection = { playlists: 0, songs: 1, albums: 2, artists: 3, subscriptions: 4 }
            for (const section of ["albums", "subscriptions", "songs", "playlists"]) {
                compare(AppSettings.setValue("library.default_tab", section), "")
                const loader = createTemporaryObject(asyncLibraryComp, tc)
                tryVerify(() => built(loader), 30000)
                wait(50)
                const tabs = findByName(loader.item, "libraryTabs")
                compare(tabs.currentIndex, tabsBySection[section], section)
                compare(loader.item.section, section)
                loader.destroy()
                const page = createTemporaryObject(libraryComp, tc)
                compare(findByName(page, "libraryTabs").currentIndex, tabsBySection[section], section + " (synchronous)")
                compare(page.section, section)
                page.destroy()
            }
            verify(AppSettings.setValue("library.default_tab", "history") !== "") // not a tab: refused
        } finally {
            AppSettings.setValue("library.default_tab", "playlists")
        }
    }

    function test_historyEmptyStateWorksSignedOut() {
        const page = createTemporaryObject(historyComp, tc)
        const state = findByName(page, "historyEmpty")
        verify(state)
        tryVerify(() => state.visible)
    }

    function test_searchLibraryScopeSignedOutOffersSignIn() {
        const page = createTemporaryObject(searchComp, tc)
        compare(page.scope, "library")
        const state = findByName(page, "searchLibrarySignedOut")
        verify(state)
        verify(state.visible)
        page.scope = "ytm"
        verify(!state.visible || !state.parent.visible)
    }

    // 1.0.1: on a newly opened search page the pill sat under "Your library" while
    // "YouTube Music" was the selected scope. The highlight must cover the selected segment
    // from the first frame, for every initial index, and follow later changes.
    function highlightCovers(control, index) {
        const h = findByName(control, "segmentHighlight")
        const seg = findByName(control, "segment" + index)
        verify(h, "highlight")
        verify(seg, "segment " + index)
        return h.visible && Math.abs(h.x - (4 + seg.x)) < 0.5 && Math.abs(h.width - seg.width) < 0.5 && seg.width > 0
    }

    function test_segmentHighlightStartsUnderTheSelectedSegment() {
        for (let start = 0; start < 3; ++start) {
            const s = createTemporaryObject(threeWayComp, tc, { currentIndex: start })
            tryVerify(() => highlightCovers(s, start), 1000, "starts under segment " + start)
            waitForRendering(s)
            verify(highlightCovers(s, start), "stays under segment " + start)
            s.currentIndex = (start + 1) % 3 // a binding change, as when the page's scope changes
            tryVerify(() => highlightCovers(s, (start + 1) % 3), 2000)
        }
        const none = createTemporaryObject(threeWayComp, tc, { currentIndex: -1 }) // indexOf() missed
        waitForRendering(none)
        verify(!findByName(none, "segmentHighlight").visible, "no selection: no pill")
        none.model = ["A", "B", "C", "D"] // model replaced: the pill follows the new delegates
        none.currentIndex = 3
        tryVerify(() => highlightCovers(none, 3), 2000)
    }

    function test_segmentHighlightInAnAsynchronouslyBuiltPage() {
        for (let start = 0; start < 3; ++start) {
            const loader = createTemporaryObject(asyncComp, tc, { start: start })
            tryCompare(loader, "status", Loader.Ready, 5000)
            tryVerify(() => highlightCovers(loader.item, start), 2000, "async, segment " + start)
        }
        const pageLoader = createTemporaryObject(asyncSearchComp, tc)
        tryCompare(pageLoader, "status", Loader.Ready, 5000)
        const toggle = findByName(pageLoader.item, "segmentHighlight").parent
        compare(toggle.currentIndex, 0)
        tryVerify(() => highlightCovers(toggle, 0), 2000, "async search page: under YouTube Music")
    }

    function test_newSearchPageHighlightsTheYouTubeMusicScope() {
        for (const scope of ["ytm", "library"]) {
            const page = createTemporaryObject(scope === "ytm" ? ytmSearchComp : searchComp, tc)
            const toggle = findByName(page, "segmentHighlight").parent
            compare(toggle.currentIndex, scope === "ytm" ? 0 : 1)
            tryVerify(() => highlightCovers(toggle, toggle.currentIndex), 1000, scope)
            waitForRendering(page)
            verify(highlightCovers(toggle, toggle.currentIndex), scope + " after the first frame")
        }
    }

    function test_segmentedControlClicksAndArrows() {
        const s = createTemporaryObject(segmentedComp, tc)
        const spy = createTemporaryObject(spySrc, tc, { target: s, signalName: "activated" })
        compare(s.currentIndex, 0)
        s.forceActiveFocus()
        keyClick(Qt.Key_Right)
        compare(s.currentIndex, 1)
        keyClick(Qt.Key_Right) // already last
        compare(s.currentIndex, 1)
        keyClick(Qt.Key_Left)
        compare(s.currentIndex, 0)
        compare(spy.count, 2)
    }
    Component { id: spySrc; SignalSpy {} }

    function test_emptyStateActionClicks() {
        const e = createTemporaryObject(emptyComp, tc)
        const spy = createTemporaryObject(spySrc, tc, { target: e, signalName: "actionClicked" })
        const button = e.children[e.children.length - 1]
        mouseClick(button)
        compare(spy.count, 1)
    }

    function test_dropdownShowsRecentAndPicksWithTheKeyboard() {
        const host = createTemporaryObject(dropdownComp, tc)
        host.model.clearRecent()
        host.model.addRecent("beach house")
        host.model.addRecent("daft punk")
        host.field.forceActiveFocus()
        tryVerify(() => host.popup.opened)
        compare(host.popup.entries.length, 2)
        compare(host.popup.entries[0].text, "daft punk") // newest first
        verify(host.popup.move(1))
        verify(host.popup.move(1))
        compare(host.popup.highlight, 1)
        verify(host.popup.activateHighlighted())
        compare(host.picks.length, 1)
        compare(host.picks[0], "beach house")
        verify(!host.popup.opened)
        // Typing filters the recent list (no network in no-engine mode).
        host.field.text = "bea"
        host.model.query = "bea"
        compare(host.popup.entries.length, 1)
        host.model.removeRecent("beach house")
        host.model.clearRecent()
        compare(host.model.recent.length, 0)
    }
}
