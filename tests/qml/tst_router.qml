import QtQuick
import QtTest
import YtmDesktop

// Router: back/forward history semantics (6.5.2).
TestCase {
    name: "Router"

    Router { id: router }

    function init() {
        router.backStack = []
        router.forwardStack = []
        router.current = { page: "home", props: {} }
    }

    function test_backAndForward() {
        router.go("explore", {})
        router.go("album", { browseId: "MPREb_1" })
        compare(router.current.page, "album")
        verify(router.canGoBack)
        verify(!router.canGoForward)
        router.back()
        compare(router.current.page, "explore")
        verify(router.canGoForward)
        router.back()
        compare(router.current.page, "home")
        verify(!router.canGoBack)
        router.forward()
        router.forward()
        compare(router.current.props.browseId, "MPREb_1")
    }

    function test_newNavigationClearsForward() {
        router.go("explore", {})
        router.back()
        verify(router.canGoForward)
        router.go("library", {})
        verify(!router.canGoForward)
    }

    function test_sameDestinationIsNotDuplicated() {
        router.go("explore", {})
        router.go("explore", {})
        compare(router.backStack.length, 1)
    }

    // Review batch 4: the sidebar opens a playlist with {playlistId, title} while a card sends
    // thumbnail and subtitle too; the same playlist must not become a second history entry.
    function test_sameDestinationWithOtherDisplaySeedsIsNotDuplicated() {
        router.go("playlist", { playlistId: "PLabc", title: "Mix", thumbnail: "https://x/y.jpg", subtitle: "Playlist" })
        router.go("playlist", { playlistId: "PLabc", title: "Mix" })
        compare(router.backStack.length, 1)
        compare(router.current.props.thumbnail, "https://x/y.jpg") // the richer seed stays
        router.go("playlist", { playlistId: "PLother", title: "Mix" })
        compare(router.backStack.length, 2)
        router.go("browse", { browseId: "FEx", browseParams: "a", title: "T" })
        router.go("browse", { browseId: "FEx", browseParams: "b", title: "T" })
        compare(router.backStack.length, 4) // params are part of the destination
    }

    function test_historyIsBounded() {
        for (let i = 0; i < 80; ++i)
            router.go("album", { browseId: "MPREb_" + i })
        compare(router.backStack.length, 50)
    }

    function test_openCardRoutesByKind() {
        verify(router.openCard({ kind: "album", browseId: "MPREb_x", title: "A" }))
        compare(router.current.page, "album")
        verify(router.openCard({ kind: "playlist", browseId: "VLPLabc", playlistId: "", title: "P" }))
        compare(router.current.props.playlistId, "PLabc") // VL prefix stripped
        verify(router.openCard({ kind: "mood", browseId: "FEmusic_moods_and_genres_category", browseParams: "ggMP", title: "Chill" }))
        compare(router.current.page, "browse")
        compare(router.current.props.browseParams, "ggMP")
        verify(!router.openCard({ kind: "song", browseId: "", videoId: "x" })) // songs play, they don't navigate
    }

    // ADR-0039: the clicked card's header travels with the route, so the next page can show it at once.
    function test_openCardCarriesTheCardHeader() {
        verify(router.openCard({ kind: "album", browseId: "MPREb_seed", title: "OCTANE", subtitle: "Album • Don Toliver", thumbnail: "https://i.ytimg.com/a.jpg" }))
        compare(router.current.props.title, "OCTANE")
        compare(router.current.props.subtitle, "Album • Don Toliver")
        compare(router.current.props.thumbnail, "https://i.ytimg.com/a.jpg")
        verify(router.openCard({ kind: "artist", browseId: "UCseed", title: "Burna Boy" }))
        compare(router.current.props.thumbnail, "") // missing fields stay empty strings
    }

    PagePlaceholder { id: placeholder; width: 800; height: 600 }

    function test_placeholderShowsTheSeedHeader() {
        placeholder.route = { page: "album", props: { title: "OCTANE", subtitle: "Album", thumbnail: "" } }
        verify(placeholder.hasHeader)
        verify(!placeholder.round)
        placeholder.route = { page: "artist", props: { title: "Burna Boy" } }
        verify(placeholder.round)
        placeholder.route = { page: "home", props: {} }
        verify(!placeholder.hasHeader) // nothing known: skeleton only
    }
}
