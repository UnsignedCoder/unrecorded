import QtQuick

// Back/forward navigation (plan 6.5.2). Entries are {page: "home" | "explore" | "library" |
// "search" ({query, scope: "ytm" | "library"}) | "history" | "linerNotes" | "assistant" | "browse" | "playlist" | "album" |
// "artist" | "themes" | "settings", props: {...}}; the shell maps page
// names to components. Mouse buttons 4/5 and Alt+Left/Right call back()/forward().
QtObject {
    id: router
    property var backStack: []
    property var forwardStack: []
    property var current: ({ page: "home", props: {} })
    readonly property bool canGoBack: backStack.length > 0
    readonly property bool canGoForward: forwardStack.length > 0
    /**
     * Which way the last navigation went, for the page transition (ADR-0150): 1 = forward
     * (go, forward: the new page comes in from the right), -1 = back (from the left),
     * 0 = in place (reset: a plain fade).
     */
    property int direction: 0

    /** Props that only seed the page's first paint; they don't make it a different destination. */
    readonly property var displayOnlyKeys: ["title", "thumbnail", "subtitle"]
    /**
     * Whether two entries open the same destination: same page and the same identifying props.
     * Callers pass different display seeds for the same playlist (the sidebar sends two keys, a
     * card four), and comparing everything added a history entry for the page already shown.
     */
    function sameDestination(a, b) {
        if (a.page !== b.page)
            return false
        const keys = new Set(Object.keys(a.props || {}).concat(Object.keys(b.props || {})))
        for (const key of keys) {
            if (displayOnlyKeys.indexOf(key) >= 0)
                continue
            if (JSON.stringify((a.props || {})[key]) !== JSON.stringify((b.props || {})[key]))
                return false
        }
        return true
    }
    /** Opens a page; re-opening the current destination (see sameDestination) does nothing. */
    function go(page, props) {
        const next = { page: page, props: props || {} }
        if (sameDestination(next, current))
            return
        backStack = backStack.concat([current]).slice(-50) // bounded history
        forwardStack = []
        direction = 1
        current = next
    }
    /**
     * Starts over at Page (account switch, 1.7.3): back/forward are dropped because their pages
     * belong to the previous identity. The shell reloads the page even if it is the same one.
     */
    function reset(page, props) {
        backStack = []
        forwardStack = []
        direction = 0
        current = { page: page || "home", props: props || {} }
    }
    function back() {
        if (!canGoBack) return
        forwardStack = forwardStack.concat([current])
        direction = -1
        current = backStack[backStack.length - 1]
        backStack = backStack.slice(0, -1)
    }
    function forward() {
        if (!canGoForward) return
        backStack = backStack.concat([current])
        direction = 1
        current = forwardStack[forwardStack.length - 1]
        forwardStack = forwardStack.slice(0, -1)
    }
    /**
     * Opens a shelf's "More"/"See all" target (7.8): VL... is a playlist, MPRE... an album,
     * a bare UC... an artist; anything else (discography MPAD..., artist sections with params,
     * new releases) is a browse page with its params.
     */
    function openMore(browseId, browseParams, title) {
        const id = String(browseId || "")
        if (id === "")
            return false
        if (id.startsWith("VL"))
            go("playlist", { playlistId: id.substring(2), title: title || "" })
        else if (id.startsWith("MPRE"))
            go("album", { browseId: id, title: title || "" })
        else if (id.startsWith("UC") && !browseParams)
            go("artist", { channelId: id, title: title || "" })
        else
            go("browse", { browseId: id, browseParams: browseParams || "", title: title || "" })
        return true
    }
    /** Opens whatever a card points to. Returns false if there's no page for it yet. */
    function openCard(card) {
        switch (card.kind) {
        case "album":
        case "single":
            go("album", { browseId: card.browseId, title: card.title, thumbnail: card.thumbnail || "", subtitle: card.subtitle || "" })
            return true
        case "playlist":
            go("playlist", { playlistId: card.playlistId !== "" ? card.playlistId : String(card.browseId).replace(/^VL/, ""), title: card.title, thumbnail: card.thumbnail || "", subtitle: card.subtitle || "" })
            return true
        case "artist":
            go("artist", { channelId: card.browseId, title: card.title, thumbnail: card.thumbnail || "", subtitle: card.subtitle || "" })
            return true
        case "mood":
            if (card.browseId === "FEmusic_charts") {
                go("charts", {})
                return true
            }
            go("browse", { browseId: card.browseId, browseParams: card.browseParams || "", title: card.title })
            return true
        default:
            if (card.browseId !== "") {
                go("browse", { browseId: card.browseId, browseParams: card.browseParams || "", title: card.title })
                return true
            }
            return false
        }
    }
}
