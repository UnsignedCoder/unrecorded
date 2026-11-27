import QtQuick
import YtmDesktop

// Custom title bar (6.5.1): back/forward, search, account, and the window buttons. Empty space
// drags the window (WindowChrome answers HTCAPTION there); `interactive` lists what takes clicks.
Rectangle {
    id: bar
    required property var router
    required property var chrome
    property alias searchField: search
    property alias maximizeButton: maxButton
    readonly property var interactive: [backButton, forwardButton, search, globalSearch, account, minButton, closeButton]
    signal searchSubmitted(string query)
    // Full-screen lyrics cover the whole window (PlayerUi.lyricsImmersive): hidden, so it neither
    // takes Tab focus nor answers WindowChrome's caption hit test under the overlay. The height
    // stays, so nothing anchored to it re-lays out.
    visible: !PlayerUi.lyricsImmersive

    /**
     * The open page's own search (playlist / album, ADR-0038), or null. A scope page has
     * `searchScopeName`, `setSearch(text)`, `searchNoMatches`, `searchComplete` and
     * `focusResults()`. While set, the field filters that page instantly (no network, no
     * suggestions) and "Search YouTube Music" next to it runs the same text globally.
     */
    property var scope: null
    readonly property bool scoped: scope !== null && scope !== undefined
    /** Set while handing the text to a global search, so the query stays in the field. */
    property bool keepTextOnScopeChange: false
    onScopeChanged: {
        if (keepTextOnScopeChange)
            keepTextOnScopeChange = false
        else if (search.text !== "")
            search.text = "" // a new page starts unfiltered; leaving one drops its filter text
        if (scope)
            scope.setSearch(search.text)
    }

    /** Runs Query as a YouTube Music search (from a playlist page: the button, the inline action, or the fallback). */
    function searchGlobally(query) {
        const q = String(query || "").trim()
        if (q === "")
            return
        fallbackTimer.stop()
        keepTextOnScopeChange = true
        search.text = q
        submitSearch(q)
        Qt.callLater(() => bar.keepTextOnScopeChange = false) // the route (and scope) change synchronously
    }
    /** Enter in a playlist's search: nothing matched â†’ YouTube Music; matches â†’ into the list. */
    function submitScoped(query) {
        if (scope.searchNoMatches)
            searchGlobally(query)
        else
            scope.focusResults()
    }
    /** The opt-in automatic fallback (Settings, `search.playlistFallbackToGlobal`). */
    function shouldFallBack() {
        return scoped && search.text.trim() !== "" && scope.searchNoMatches && scope.searchComplete
               && AppSettings.value("search.playlistFallbackToGlobal") === true
    }
    // Waits for a pause in typing, so it doesn't leave the playlist mid-word.
    Timer {
        id: fallbackTimer
        interval: 900
        onTriggered: if (bar.shouldFallBack()) bar.searchGlobally(search.text)
    }
    Connections {
        target: bar.scoped ? bar.scope : null
        ignoreUnknownSignals: true
        function onSearchNoMatchesChanged() { bar.shouldFallBack() ? fallbackTimer.restart() : fallbackTimer.stop() }
        function onSearchCompleteChanged() { if (bar.shouldFallBack()) fallbackTimer.restart() }
    }

    implicitHeight: 56
    color: Theme.background

    Row {
        anchors.left: parent.left
        anchors.leftMargin: Theme.spacing.m
        anchors.verticalCenter: parent.verticalCenter
        spacing: Theme.spacing.xs
        IconButton {
            id: backButton
            iconName: "arrow-back"
            toolTip: qsTr("Back (Alt+Left)")
            enabled: bar.router.canGoBack
            onClicked: bar.router.back()
        }
        IconButton {
            id: forwardButton
            iconName: "arrow-forward"
            toolTip: qsTr("Forward (Alt+Right)")
            enabled: bar.router.canGoForward
            onClicked: bar.router.forward()
        }
    }

    Row {
        id: searchRow
        anchors.centerIn: parent
        spacing: Theme.spacing.s
        SearchField {
            id: search
            objectName: "titleSearch"
            anchors.verticalCenter: parent.verticalCenter
            width: Math.max(200, Math.min(560, bar.width - 520) - (globalSearch.visible ? globalSearch.width + searchRow.spacing : 0))
            placeholderText: bar.scoped ? qsTr("Search in %1").arg(bar.scope.searchScopeName) : qsTr("Search songs, albums, artists, podcasts")
            onSubmitted: (query) => bar.scoped ? bar.submitScoped(query) : bar.submitSearch(query)
            onTextChanged: {
                if (!bar.scope)
                    return
                bar.scope.setSearch(text) // instant, local: the page's in-playlist filter
                bar.shouldFallBack() ? fallbackTimer.restart() : fallbackTimer.stop()
            }
            // Suggestions dropdown (7.9.1): arrows move its highlight, Enter picks it. On a
            // playlist page Down moves into the filtered list instead.
            Keys.onDownPressed: (event) => event.accepted = bar.scoped ? bar.scope.focusResults() : suggestions.move(1)
            Keys.onUpPressed: (event) => event.accepted = !bar.scoped && suggestions.move(-1)
            Keys.onReturnPressed: (event) => event.accepted = !bar.scoped && suggestions.activateHighlighted()
            Keys.onEnterPressed: (event) => event.accepted = !bar.scoped && suggestions.activateHighlighted()
        }
        Button {
            id: globalSearch
            objectName: "globalSearchButton"
            anchors.verticalCenter: parent.verticalCenter
            visible: bar.scoped
            variant: "tonal"
            iconName: "search"
            text: qsTr("Search YouTube Music")
            enabled: search.text.trim() !== ""
            Accessible.description: qsTr("Search all of YouTube Music for what's typed")
            onClicked: bar.searchGlobally(search.text)
        }
    }
    SearchSuggestionsModel { id: suggestModel }
    SearchSuggestions {
        id: suggestions
        field: search
        suggestModel: suggestModel
        suppressed: bar.scoped
        onPicked: (text) => { search.text = text; bar.submitSearch(text) }
    }
    /** Records the search in the recent list, then hands it to the shell. */
    function submitSearch(query) {
        suggestModel.addRecent(query)
        suggestions.dismissed = true
        suggestions.close()
        bar.searchSubmitted(query)
    }

    Row {
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        spacing: Theme.spacing.xs

        Button {
            id: account
            anchors.verticalCenter: parent.verticalCenter
            variant: EngineBridge.signedIn ? "text" : "tonal"
            text: EngineBridge.signedIn ? (EngineBridge.accountName !== "" ? EngineBridge.accountName : qsTr("Account")) : qsTr("Sign in")
            Accessible.name: EngineBridge.signedIn ? qsTr("Account menu, signed in as %1").arg(text) : qsTr("Sign in")
            onClicked: {
                if (!EngineBridge.signedIn)
                    EngineBridge.signIn()
                else
                    accountMenu.popup(account, account.width - accountMenu.implicitWidth, account.height)
            }
            // 1.7.3: switch between the session's Google accounts and brand accounts.
            AccountMenu {
                id: accountMenu
                onSettingsRequested: bar.router.go("settings", {})
            }
        }
        Item { width: Theme.spacing.s; height: 1 }

        // Window buttons: Windows-style rectangles, close turns red.
        WindowButton {
            id: minButton
            iconName: "window-minimize"
            toolTip: qsTr("Minimize")
            onClicked: bar.chrome.minimize()
        }
        WindowButton {
            id: maxButton
            iconName: bar.chrome.maximized ? "window-restore" : "window-maximize"
            toolTip: bar.chrome.maximized ? qsTr("Restore") : qsTr("Maximize")
            // Non-client for Snap Layouts: hover/press come from WindowChrome, not the mouse.
            forcedHover: bar.chrome.maximizeHovered
            forcedDown: bar.chrome.maximizePressed
            onClicked: bar.chrome.toggleMaximize() // keyboard / accessibility path
        }
        WindowButton {
            id: closeButton
            iconName: "window-close"
            toolTip: qsTr("Close")
            danger: true
            onClicked: bar.chrome.close()
        }
    }
}
