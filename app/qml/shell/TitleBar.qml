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
    readonly property var interactive: [backButton, forwardButton, search, account, minButton, closeButton]
    signal searchSubmitted(string query)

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

    SearchField {
        id: search
        anchors.centerIn: parent
        width: Math.min(560, bar.width - 520)
        placeholderText: qsTr("Search songs, albums, artists, podcasts")
        onSubmitted: (query) => bar.submitSearch(query)
        // Suggestions dropdown (7.9.1): arrows move its highlight, Enter picks it.
        Keys.onDownPressed: (event) => event.accepted = suggestions.move(1)
        Keys.onUpPressed: (event) => event.accepted = suggestions.move(-1)
        Keys.onReturnPressed: (event) => event.accepted = suggestions.activateHighlighted()
        Keys.onEnterPressed: (event) => event.accepted = suggestions.activateHighlighted()
    }
    SearchSuggestionsModel { id: suggestModel }
    SearchSuggestions {
        id: suggestions
        field: search
        suggestModel: suggestModel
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
            onClicked: if (!EngineBridge.signedIn) EngineBridge.signIn()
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
