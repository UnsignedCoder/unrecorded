import QtQml
import QtQuick
import QtQuick.Window
import YtmDesktop

// The app shell (plan 6.5): custom title bar with Snap Layouts, sidebar, routed pages with
// back/forward history, offline + fallback banners and the player bar.
Window {
    id: root
    width: 1280
    height: 820
    minimumWidth: 900
    minimumHeight: 600
    visible: true
    color: Theme.background
    title: qsTr("YTM Desktop")

    Router { id: appRouter }

    WindowChrome {
        id: windowChrome
        window: root
        titleBar: appTitleBar
        maximizeButton: appTitleBar.maximizeButton
        interactiveItems: appTitleBar.interactive
    }

    TitleBar {
        id: appTitleBar
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        router: appRouter
        chrome: windowChrome
        onSearchSubmitted: (query) => appRouter.go("search", { query: query })
    }

    // Skinnable slots (6.7): the built-in component, or the active skin's replacement.
    Loader {
        id: sidebar
        anchors.left: parent.left
        anchors.top: appTitleBar.bottom
        anchors.bottom: banners.top
        width: item ? item.implicitWidth : 240
        // Reading `revision` makes the binding re-run on every skin (re)load: a bare function call wouldn't.
        source: SkinManager.revision >= 0 ? SkinManager.componentUrl("Sidebar") : ""
        // `"router" in item`, not `item.router !== undefined`: an unset var property *is* undefined,
        // so that test never passed and the sidebar's nav did nothing.
        onLoaded: if ("router" in item) item.router = appRouter
    }

    // Routed content. Pages are re-created on navigation (their models reload; history is cheap).
    Loader {
        id: content
        anchors.left: sidebar.right
        anchors.right: parent.right
        anchors.top: appTitleBar.bottom
        anchors.bottom: banners.top
        clip: true
        focus: true
        sourceComponent: {
            switch (appRouter.current.page) {
            case "home": return homePage
            case "explore": return explorePage
            case "library": return libraryPage
            case "search": return searchPage
            case "history": return historyPage
            case "browse": return browsePage
            case "playlist": return trackListPage
            case "album": return trackListPage
            case "artist": return artistPage
            case "themes": return themesPage
            }
            return homePage
        }
    }

    Component { id: homePage; ShelfPage { router: appRouter; browseId: "FEmusic_home"; onToast: (t) => toasts.show(t) } }
    Component { id: explorePage; ShelfPage { router: appRouter; browseId: "FEmusic_explore"; heading: qsTr("Explore"); onToast: (t) => toasts.show(t) } }
    Component {
        id: searchPage
        SearchPage { router: appRouter; query: appRouter.current.props.query || ""; scope: appRouter.current.props.scope || "ytm"; onToast: (t) => toasts.show(t) }
    }
    Component { id: historyPage; HistoryPage { router: appRouter; onToast: (t) => toasts.show(t) } }
    Component {
        id: browsePage
        ShelfPage {
            router: appRouter
            browseId: appRouter.current.props.browseId || ""
            browseParams: appRouter.current.props.browseParams || ""
            heading: appRouter.current.props.title || ""
            onToast: (t) => toasts.show(t)
        }
    }
    Component {
        id: trackListPage
        TrackListPage {
            router: appRouter
            kind: appRouter.current.page
            sourceId: appRouter.current.page === "album" ? (appRouter.current.props.browseId || "") : (appRouter.current.props.playlistId || "")
        }
    }
    Component { id: libraryPage; LibraryPage { router: appRouter } }
    Component { id: themesPage; ThemesPage {} }
    Component {
        id: artistPage
        PlaceholderPage { title: appRouter.current.props.title || qsTr("Artist"); note: qsTr("Artist pages arrive with Phase 7.8.") }
    }

    Column {
        id: banners
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: playerBar.visible ? playerBar.top : parent.bottom
        Banner {
            width: parent.width
            visible: !EngineBridge.online
            iconName: "offline"
            text: qsTr("You're offline. Downloaded music still plays.")
        }
        Banner {
            width: parent.width
            visible: EngineBridge.showFallbackBanner
            iconName: "radio"
            text: qsTr("Playing through YouTube's own player: native streaming is unavailable right now.")
        }
    }

    Loader {
        id: playerBar
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: item && item.visible ? item.implicitHeight : 0
        visible: item ? item.visible : false
        // Reading `revision` makes the binding re-run on every skin (re)load: a bare function call wouldn't.
        source: SkinManager.revision >= 0 ? SkinManager.componentUrl("PlayerBar") : ""
    }

    // Skins are code: nothing from a skin runs before the user accepts this once per skin.
    Dialog {
        id: skinConsent
        property string skinId
        property string skinName
        title: qsTr("Use the skin “%1”?").arg(skinName)
        acceptText: qsTr("I trust it, use it")
        destructive: true
        Label {
            width: 420
            wrapMode: Text.Wrap
            text: qsTr("Skins are code that runs inside the app. A malicious skin could change what you see or act as you (play, like, edit playlists). Skins can't reach the network or your files. Only use skins from people you trust.")
        }
        onAccepted: SkinManager.trust(skinId)
    }
    Connections {
        target: SkinManager
        function onConsentNeeded(id, name) { skinConsent.skinId = id; skinConsent.skinName = name; skinConsent.open() }
        function onReloaded() { toasts.show(qsTr("Skin reloaded")) }
    }

    ToastHost {
        id: toasts
        anchors.bottom: banners.top
        anchors.bottomMargin: Theme.spacing.l
        z: 10
    }
    Connections {
        target: EngineBridge
        function onToast(message) { toasts.show(message) }
        function onSignInFinished(ok, message) { toasts.show(ok ? qsTr("Signed in as %1").arg(message) : qsTr("Sign-in failed: %1").arg(message)) }
    }

    // Mouse back/forward buttons (4/5) anywhere in the window.
    TapHandler {
        acceptedButtons: Qt.BackButton | Qt.ForwardButton
        onTapped: (point, button) => button === Qt.BackButton ? appRouter.back() : appRouter.forward()
    }
    Shortcut { sequences: ["Alt+Left", StandardKey.Back]; onActivated: appRouter.back() }
    Shortcut { sequences: ["Alt+Right", StandardKey.Forward]; onActivated: appRouter.forward() }
    Shortcut { sequences: ["Ctrl+L", "Ctrl+F", "/"]; onActivated: appTitleBar.searchField.forceActiveFocus() }
    Shortcut { sequence: "F5"; onActivated: EngineBridge.syncLibrary() }
    Shortcut {
        sequence: "Space"
        enabled: !appTitleBar.searchField.activeFocus
        onActivated: PlayerBridge.togglePause()
    }
}
