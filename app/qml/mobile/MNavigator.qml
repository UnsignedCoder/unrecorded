import QtQuick
import YtmDesktop

// Per-tab back stacks (14.5.2, 14.5.3, MOBILE_UX.md "Back and predictive back"). Three tabs
// (ADR-0262 keeps Explore inside Search): each has its own Router, so switching tabs keeps
// every tab's history. It has the Router API the desktop menus and PlayerUi call (go, back,
// openCard, openMore, current), acting on the selected tab.
//
// Back order: the top sheet or overlay (the shell asks MOverlays first), then the tab's stack,
// then the Home tab, then leave the app (the task moves to the back; playback goes on).
QtObject {
    id: nav
    readonly property var tabs: ["home", "search", "library"]
    property int currentTab: 0
    readonly property string currentTabName: tabs[currentTab]
    readonly property Router homeRouter: Router { current: ({ page: "home", props: {} }) }
    readonly property Router searchRouter: Router { current: ({ page: "search", props: {} }) }
    readonly property Router libraryRouter: Router { current: ({ page: "library", props: {} }) }
    readonly property var routers: [homeRouter, searchRouter, libraryRouter]
    readonly property Router router: routers[currentTab]
    readonly property var current: router.current
    readonly property bool canGoBack: router.canGoBack
    readonly property int direction: router.direction
    /** Re-selecting the current tab: the page scrolls to the top first (the shell listens). */
    signal scrollToTopRequested()
    /** Back past the Home root: the shell leaves the app (MobilePlatform.moveTaskToBack). */
    signal leaveRequested()

    function tabIndex(name) { return tabs.indexOf(name) }

    /** Selects a tab. Selecting the current one scrolls to the top, then pops to the tab's root. */
    function selectTab(index, atTop) {
        if (index < 0 || index >= tabs.length)
            return
        if (index !== currentTab) {
            currentTab = index
            return
        }
        if (!atTop) {
            scrollToTopRequested()
            return
        }
        popToRoot()
    }
    function popToRoot() {
        const r = router
        while (r.canGoBack)
            r.back()
        r.forwardStack = []
    }
    function go(page, props) { router.go(page, props) }
    function openCard(card) { return router.openCard(card) }
    function openMore(browseId, browseParams, title) { return router.openMore(browseId, browseParams, title) }
    function reset(page, props) {
        for (let i = 0; i < routers.length; ++i)
            routers[i].reset(tabs[i], {})
        currentTab = Math.max(0, tabIndex(page || "home"))
    }
    /**
     * One Back press for the pages (overlays are handled by the shell first).
     * @return "page" (popped), "tab" (went to Home) or "leave".
     */
    function back() {
        if (router.canGoBack) {
            router.back()
            router.forwardStack = [] // phones have no Forward
            return "page"
        }
        if (currentTab !== 0) {
            currentTab = 0
            return "tab"
        }
        leaveRequested()
        return "leave"
    }
    /** What Back would reveal (the predictive back preview): "page", "tab" or "leave". */
    function backTarget() {
        return router.canGoBack ? "page" : currentTab !== 0 ? "tab" : "leave"
    }
}
