import QtQuick

// Back/forward navigation (plan 6.5.2). Entries are {page: "home" | "explore" | "library" |
// "search" ({query, scope: "ytm" | "library"}) | "history" | "browse" | "playlist" | "album" |
// "artist" | "themes" | "settings", props: {...}}; the shell maps page
// names to components. Mouse buttons 4/5 and Alt+Left/Right call back()/forward().
QtObject {
    id: router
    property var backStack: []
    property var forwardStack: []
    property var current: ({ page: "home", props: {} })
    readonly property bool canGoBack: backStack.length > 0
    readonly property bool canGoForward: forwardStack.length > 0

    /** Opens a page; re-opening the current page with the same props does nothing. */
    function go(page, props) {
        const next = { page: page, props: props || {} }
        if (JSON.stringify(next) === JSON.stringify(current))
            return
        backStack = backStack.concat([current]).slice(-50) // bounded history
        forwardStack = []
        current = next
    }
    function back() {
        if (!canGoBack) return
        forwardStack = forwardStack.concat([current])
        current = backStack[backStack.length - 1]
        backStack = backStack.slice(0, -1)
    }
    function forward() {
        if (!canGoForward) return
        backStack = backStack.concat([current])
        current = forwardStack[forwardStack.length - 1]
        forwardStack = forwardStack.slice(0, -1)
    }
    /** Opens whatever a card points to. Returns false if there's no page for it yet. */
    function openCard(card) {
        switch (card.kind) {
        case "album":
        case "single":
            go("album", { browseId: card.browseId, title: card.title })
            return true
        case "playlist":
            go("playlist", { playlistId: card.playlistId !== "" ? card.playlistId : String(card.browseId).replace(/^VL/, ""), title: card.title })
            return true
        case "artist":
            go("artist", { channelId: card.browseId, title: card.title })
            return true
        case "mood":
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
