import QtQuick
import YtmDesktop

// The base of every phone page (14.5.2): what the shell gives a page and reads back. A page
// sets `title` (the top app bar shows it) and `flickable` (its scrolling content: the top bar
// tints once it scrolls, Back-to-top uses it). It keeps `bottomClearance` free at the end of
// its content so the last item clears the mini player, the navigation bar and the gesture area.
FocusScope {
    id: page
    /** The route this page shows ({page, props}). */
    property var route: ({ page: "", props: {} })
    /** The shell's MNavigator (Router API). */
    property var nav: null
    /** Demo content (the desktop preview); null in the app until the real pages land (14.6). */
    property var demo: null
    property string title: ""
    /** The page's own header shows the title: the top app bar shows it only once scrolled. */
    property bool headerShowsTitle: false
    property Flickable flickable: null
    /**
     * The page draws under the top app bar and the status bar (an edge-to-edge artwork header,
     * ADR-0307): the bar stays clear until `headerCollapsed`, then turns solid with the title.
     */
    property bool immersive: false
    /** An immersive page's header has scrolled away under the bar. */
    property bool headerCollapsed: scrolled
    /** Height of the status bar plus the top app bar (what an immersive page draws under). */
    property real topClearance: 0
    /** The shell has set the page up (nav, demo, sizes): models may start loading. */
    property bool ready: false
    property real bottomClearance: 0
    property real sideMargin: 16
    property string sizeClass: "compact"
    readonly property bool scrolled: flickable !== null && flickable.contentY > flickable.originY + 1

    /** A snackbar: text, optional action label and function (the shell shows it). */
    signal toast(string text, string actionText, var action)
    /** A row's or card's ⋮ / long-press: the shell opens the context sheet through ItemMenus. */
    signal menuRequested(var item, Item anchor)
    /** Play these track maps from Index (the shell hands them to the player: EngineBridge.playTracks). */
    signal playRequested(var tracks, int index, string context)

    /** Opens what a card points to (the desktop's rule): songs and videos play, the rest open their page. */
    function openCard(card) {
        if (card.videoId && (card.kind === "song" || card.kind === "video" || card.kind === "episode")) {
            playRequested([{ videoId: card.videoId, title: card.title, thumbnail: card.thumbnail || "", artists: card.artists || [],
                             artistsText: (card.artists || []).map(a => a.name).join(", ") }], 0, card.title)
            return
        }
        if (!nav || !nav.openCard(card))
            toast(qsTr("Nothing to open here yet"), "", null)
    }
    /** Back on this page before the shell pops it (a search clears its query first). True = handled. */
    function handleBack() { return false }

    function scrollToTop() {
        if (!flickable)
            return
        toTop.to = flickable.originY
        toTop.restart()
    }
    NumberAnimation {
        id: toTop
        target: page.flickable
        property: "contentY"
        duration: Theme.motion.slow
        easing.type: Easing.BezierSpline
        easing.bezierCurve: MTokens.emphasizedDecelerate
    }
}
