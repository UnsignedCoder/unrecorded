import QtQuick
import QtTest
import YtmDesktop

// Phase 7 page routing and page components (7.4, 7.5, 7.7, 7.8), no engine and no network.
TestCase {
    id: tc
    name: "PageRoutes"
    width: 1000
    height: 700
    visible: true
    when: windowShown

    Router { id: router }

    Component { id: trackShelfComp; TrackShelf { width: 900 } }
    Component { id: moodComp; MoodTile { card: ({ kind: "mood", title: "Chill", browseId: "FEmusic_moods_and_genres_category", browseParams: "p" }) } }
    Component { id: collectionComp; TrackListPage { router: router; width: 1000; height: 700 } }
    Component { id: artistComp; ArtistPage { router: router; width: 1000; height: 700 } }
    Component { id: spyComp; SignalSpy {} }

    function init() {
        router.backStack = []
        router.forwardStack = []
        router.current = { page: "home", props: {} }
    }

    function test_seeAllTargets() {
        verify(router.openMore("VLOLAK5uy_top", "ggMCCAI", "Top songs"))
        compare(router.current.page, "playlist")
        compare(router.current.props.playlistId, "OLAK5uy_top")
        router.openMore("MPADUC1", "DISCOGRAPHY", "Singles")
        compare(router.current.page, "browse")
        compare(router.current.props.browseParams, "DISCOGRAPHY")
        router.openMore("UC1", "LIVE", "Live performances")
        compare(router.current.page, "browse") // an artist section, not the artist page
        router.openMore("UC2", "", "")
        compare(router.current.page, "artist")
        router.openMore("MPREb_1", "", "")
        compare(router.current.page, "album")
        verify(!router.openMore("", "", ""))
    }

    function test_chartsButtonOpensTheChartsPage() {
        verify(router.openCard({ kind: "mood", title: "Charts", browseId: "FEmusic_charts", browseParams: "" }))
        compare(router.current.page, "charts")
    }

    function test_trackShelfLaysOutColumnsAndPlaysFromTheRightIndex() {
        const tracks = []
        for (let i = 0; i < 10; ++i)
            tracks.push({ videoId: "v" + i, title: "Song " + i, artistsText: "A", playable: true })
        const shelf = createTemporaryObject(trackShelfComp, tc, { shelf: { title: "Quick picks", tracks: tracks }, rowsPerColumn: 4 })
        compare(shelf.columnCount, 3)
        const spy = createTemporaryObject(spyComp, tc, { target: shelf, signalName: "play" })
        shelf.play(tracks, 5)
        compare(spy.count, 1)
        compare(spy.signalArguments[0][1], 5)
    }

    function test_moodTileOpensItsCard() {
        const tile = createTemporaryObject(moodComp, tc)
        const spy = createTemporaryObject(spyComp, tc, { target: tile, signalName: "opened" })
        mouseClick(tile)
        compare(spy.count, 1)
        compare(spy.signalArguments[0][0].browseParams, "p")
        compare(tile.Accessible.name, "Chill")
    }

    function test_collectionPageOffersItsFilterAndNoEditsWhenNotOwned() {
        const page = createTemporaryObject(collectionComp, tc, { kind: "playlist", sourceId: "" })
        verify("searchScopeName" in page) // the title bar's search scope (ADR-0038)
        compare(page.searchScopeName, "this playlist")
        compare(page.collection.editable, false)
        page.setSearch("abc")
        compare(page.collection.filter, "abc")
        compare(page.collection.count, 0)
        verify(page.searchNoMatches)
        verify(page.searchComplete)
        verify(!page.focusResults()) // nothing to move into
        verify(!page.removeTrack("no-such-row")) // the menu's remove finds nothing to remove
    }

    function test_artistPageStartsEmptyWithoutAnEngine() {
        const page = createTemporaryObject(artistComp, tc, { channelId: "" })
        compare(page.count, 0)
    }
}
