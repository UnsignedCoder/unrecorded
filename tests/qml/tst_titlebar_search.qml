import QtQuick
import QtTest
import YtmDesktop

// The title-bar search on a playlist page (ADR-0038): it filters the page, "Search YouTube
// Music" runs the same text globally, Enter with no match goes global, and the opt-in
// automatic fallback. No engine, no network.
TestCase {
    id: tc
    name: "TitleBarSearch"
    width: 1300
    height: 300
    visible: true
    when: windowShown

    Router { id: testRouter }
    QtObject {
        id: fakeChrome
        property bool maximized: false
        property bool maximizeHovered: false
        property bool maximizePressed: false
        function minimize() {}
        function toggleMaximize() {}
        function close() {}
    }
    // What TrackListPage offers as a scope: "halo" matches, anything else doesn't.
    Component {
        id: scopeComp
        QtObject {
            property string searchScopeName: "Road Trip"
            property string last: ""
            readonly property bool searchNoMatches: last.trim() !== "" && last.trim() !== "halo"
            property bool searchComplete: true
            property int focused: 0
            function setSearch(text) { last = text }
            function focusResults() { focused++; return true }
        }
    }
    // Like the shell, a submitted search opens the search page at once: no scope any more.
    Component { id: barComp; TitleBar { width: 1300; router: testRouter; chrome: fakeChrome; onSearchSubmitted: scope = null } }
    Component { id: spyComp; SignalSpy {} }
    Component { id: pageComp; TrackListPage { router: testRouter; width: 1000; height: 600 } }

    function findByName(item, name) {
        if (!item) return null
        if (item.objectName === name) return item
        for (let i = 0; i < item.children.length; ++i) {
            const found = findByName(item.children[i], name)
            if (found) return found
        }
        return null
    }

    function makeBar() {
        const bar = createTemporaryObject(barComp, tc)
        const spy = createTemporaryObject(spyComp, tc, { target: bar, signalName: "searchSubmitted" })
        return { bar: bar, spy: spy, button: findByName(bar, "globalSearchButton") }
    }

    function cleanup() {
        AppSettings.setValue("search.playlistFallbackToGlobal", false)
    }

    function test_onAPlaylistTheFieldFiltersThatPlaylist() {
        const t = makeBar()
        const scope = createTemporaryObject(scopeComp, tc)
        verify(!t.button.visible)
        compare(t.bar.searchField.placeholderText, "Search songs, albums, artists, podcasts")
        t.bar.scope = scope
        verify(t.bar.scoped)
        compare(t.bar.searchField.placeholderText, "Search in Road Trip")
        verify(t.button.visible)
        verify(!t.button.enabled) // nothing typed yet
        t.bar.searchField.forceActiveFocus()
        keyClick(Qt.Key_H); keyClick(Qt.Key_A); keyClick(Qt.Key_L); keyClick(Qt.Key_O)
        compare(scope.last, "halo") // instant, letter by letter
        compare(t.spy.count, 0)     // no global search while filtering
        keyClick(Qt.Key_Return)     // matches: Enter moves into the list
        compare(scope.focused, 1)
        compare(t.spy.count, 0)
        // The button runs the same text as a YouTube Music search.
        verify(t.button.enabled)
        mouseClick(t.button)
        compare(t.spy.count, 1)
        compare(t.spy.signalArguments[0][0], "halo")
    }

    function test_enterWithNoMatchSearchesGloballyAndLeavingClearsTheFilter() {
        const t = makeBar()
        const scope = createTemporaryObject(scopeComp, tc)
        t.bar.scope = scope
        t.bar.searchField.forceActiveFocus()
        t.bar.searchField.text = "zzz top"
        verify(scope.searchNoMatches)
        keyClick(Qt.Key_Return)
        compare(t.spy.count, 1)
        compare(t.spy.signalArguments[0][0], "zzz top")
        // The shell then opens the search page: no scope, and the query stays in the field.
        t.bar.scope = null
        compare(t.bar.searchField.text, "zzz top")
        verify(!t.button.visible)
        // Opening another playlist starts unfiltered.
        const other = createTemporaryObject(scopeComp, tc)
        t.bar.scope = other
        compare(t.bar.searchField.text, "")
        compare(other.last, "")
    }

    function test_theAutomaticFallbackIsOptInAndWaitsForAPause() {
        const t = makeBar()
        const scope = createTemporaryObject(scopeComp, tc)
        t.bar.scope = scope
        t.bar.searchField.text = "nothing here"
        wait(1200)
        compare(t.spy.count, 0) // off by default: only the inline action / button / Enter
        compare(AppSettings.setValue("search.playlistFallbackToGlobal", true), "")
        t.bar.searchField.text = "nothing there"
        compare(t.spy.count, 0) // not mid-typing
        tryCompare(t.spy, "count", 1, 3000)
        compare(t.spy.signalArguments[0][0], "nothing there")
    }

    function test_theFallbackWaitsUntilThePlaylistIsFullyLoaded() {
        compare(AppSettings.setValue("search.playlistFallbackToGlobal", true), "")
        const t = makeBar()
        const scope = createTemporaryObject(scopeComp, tc, { searchComplete: false })
        t.bar.scope = scope
        t.bar.searchField.text = "later song"
        wait(1200)
        compare(t.spy.count, 0) // more batches may still match
        scope.searchComplete = true
        tryCompare(t.spy, "count", 1, 3000)
    }

    function test_thePlaylistPageShowsTheNoMatchAction() {
        const page = createTemporaryObject(pageComp, tc, { kind: "playlist", sourceId: "" })
        const spy = createTemporaryObject(spyComp, tc, { target: page, signalName: "globalSearchRequested" })
        page.setSearch("daft punk")
        verify(page.searchNoMatches)
        const action = findByName(page.headerItem, "noMatchesGlobalSearch")
        verify(action !== null)
        verify(action.visible)
        compare(action.text, "Search YouTube Music for “daft punk”")
        waitForRendering(page)
        tryVerify(() => action.width > 0)
        mouseClick(action)
        compare(spy.count, 1)
        compare(spy.signalArguments[0][0], "daft punk")
        verify(!findByName(page.headerItem, "loadAllProgress").visible) // nothing loading
    }
}
