import QtQuick
import QtTest
import YtmDesktop

// Cached pages and animated refreshes (ADR-0180 to ADR-0182), no engine and no network:
// every list that a refresh can change has add/remove/displaced/move transitions on Theme
// tokens, a cached route shows no skeleton, and rows inserted above the viewport leave what is
// on screen where it was.
TestCase {
    id: tc
    name: "CachedPages"
    width: 1000
    height: 700
    visible: true
    when: windowShown

    Router { id: router }

    Component { id: shelfPageComp; ShelfPage { router: router; width: 1000; height: 700 } }
    Component { id: trackListComp; TrackListPage { router: router; width: 1000; height: 700 } }
    Component { id: gridComp; CardGrid { width: 800; height: 600 } }
    Component { id: carouselComp; ShelfCarousel { width: 800 } }
    Component { id: placeholderComp; PagePlaceholder { width: 800; height: 600 } }
    Component { id: listModelComp; ListModel {} }

    function cleanup() {
        AppSettings.setValue("ui.motion.enabled", true)
        AppSettings.setValue("ui.motion.speed", "normal")
    }

    // The durations themselves are checked statically: EveryQmlAnimationDurationIsAThemeToken
    // (ytm_app_tests) fails the build's tests for any duration that isn't a Theme.motion token.
    function checkTransitions(view, what) {
        for (const kind of ["add", "remove", "displaced", "move"]) {
            verify(view[kind] !== null && view[kind] !== undefined, what + " has a " + kind + " transition")
            verify(view[kind].enabled, what + " " + kind + " is enabled")
        }
    }

    function test_everyRefreshableListAnimatesWithThemeTokens() {
        checkTransitions(createTemporaryObject(shelfPageComp, tc), "ShelfPage")
        checkTransitions(createTemporaryObject(trackListComp, tc, { kind: "playlist", sourceId: "" }), "TrackListPage")
        checkTransitions(createTemporaryObject(gridComp, tc), "CardGrid")
        checkTransitions(createTemporaryObject(carouselComp, tc).view, "ShelfCarousel")
    }

    function test_animationOffMakesRefreshesInstant() {
        verify(Theme.motion.list > 0)
        compare(AppSettings.setValue("ui.motion.enabled", false), "")
        compare(Theme.motion.list, 0) // every refresh transition reads this token: the change is instant
        const page = createTemporaryObject(shelfPageComp, tc)
        verify(page.add !== null)
    }

    function test_aCachedRouteShowsNoSkeleton() {
        const placeholder = createTemporaryObject(placeholderComp, tc, { route: { page: "library", props: {} } })
        const skeleton = findChild(placeholder, "placeholderSkeleton")
        verify(skeleton !== null)
        verify(placeholder.cached) // the library is local
        verify(!skeleton.visible)
        // Never seen (no engine, nothing cached): the skeleton answers the click as before.
        placeholder.route = { page: "home", props: {} }
        verify(!placeholder.cached)
        verify(skeleton.visible)
        placeholder.route = { page: "playlist", props: { playlistId: "PLnever", title: "Never seen" } }
        verify(!placeholder.cached)
        verify(skeleton.visible)
    }

    function test_anEmptyShelfPageShowsItsSkeletonOnlyWhileNothingIsShown() {
        const page = createTemporaryObject(shelfPageComp, tc)
        // A background refresh (count > 0) never shows the footer skeleton: only continuations do.
        compare(page.footerItem.height, 0)
        verify(!page.source.refreshing)
        verify(!page.source.loadingMore)
    }

    function test_aCarouselTakesAnItemModelAndFollowsItsChanges() {
        const items = createTemporaryObject(listModelComp, tc)
        for (const t of ["One", "Two", "Three"])
            items.append({ key: "album:" + t, entry: { kind: "album", title: t, subtitle: "", browseId: "MPREb_" + t, thumbnail: "" } })
        const carousel = createTemporaryObject(carouselComp, tc, { shelf: { title: "New releases" }, items: items })
        const view = carousel.view
        const titleAt = (i) => view.itemAtIndex(i) ? view.itemAtIndex(i).card.title : ""
        tryCompare(view, "count", 3)
        tryVerify(() => titleAt(0) === "One")
        // Views apply model changes at their next layout: wait for it, as a frame would.
        items.move(2, 0, 1) // a refresh moved "Three" to the front
        tryVerify(() => titleAt(0) === "Three", 2000, "moved to the front")
        items.remove(1)     // and dropped "One"
        tryCompare(view, "count", 2)
        items.insert(1, { key: "album:Four", entry: { kind: "album", title: "Four", subtitle: "", browseId: "MPREb_4", thumbnail: "" } })
        tryCompare(view, "count", 3)
        tryVerify(() => titleAt(1) === "Four", 2000, "inserted in place")
        // Without an item model it still takes the plain array (artist pages, related).
        const plain = createTemporaryObject(carouselComp, tc, { shelf: { title: "Plain", cards: [{ kind: "album", title: "Solo", subtitle: "", browseId: "MPREb_s", thumbnail: "" }] } })
        tryCompare(plain.view, "count", 1)
        tryVerify(() => plain.view.itemAtIndex(0) && plain.view.itemAtIndex(0).card.title === "Solo")
    }

    Component {
        id: anchoredListComp
        ListView {
            id: list
            width: 400
            height: 300
            model: ListModel {}
            add: Transition { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.list } }
            displaced: Transition { NumberAnimation { property: "y"; duration: Theme.motion.list } }
            delegate: Rectangle {
                required property string label
                width: 400
                height: 50
                objectName: label
            }
        }
    }

    function test_rowsInsertedAboveTheViewportLeaveWhatIsOnScreenInPlace() {
        const list = createTemporaryObject(anchoredListComp, tc)
        for (let i = 0; i < 60; ++i)
            list.model.append({ label: "row" + i })
        list.contentY = 1000 // row20 at the top
        wait(Theme.motion.list + 50)
        const before = list.itemAtIndex(20)
        verify(before !== null)
        const onScreen = before.y - list.contentY
        list.model.insert(0, { label: "new-a" })
        list.model.insert(0, { label: "new-b" })
        list.model.remove(5)
        wait(Theme.motion.list * 2 + 100)
        // The same row (now at index 21) is still where the reader was looking.
        const after = list.itemAtIndex(21)
        compare(after.objectName, "row20")
        compare(after.y - list.contentY, onScreen)
    }
}
