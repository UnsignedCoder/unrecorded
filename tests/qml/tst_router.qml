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
}
