import QtQml
import QtQuick
import QtQuick.Window
import YtmDesktop

// The app shell (plan 6.5): custom title bar with Snap Layouts, sidebar, routed pages with
// back/forward history, offline + fallback banners and the player bar. Main.qml creates it once
// the engine exists (ADR-0210): every bridge and model in here reads the engine, so nothing of
// it is built before. Main.qml keeps the window, its chrome and the startup animation, which
// show from the first frame while the engine starts.
Item {
    id: root
    /** The main window (Main.qml's root). */
    required property Window appWindow
    /** The window's frame handling (Main.qml); the title bar registers its items with it. */
    required property WindowChrome chrome
    /** The title bar: WindowChrome's caption band. */
    readonly property alias titleBar: appTitleBar
    /** Title-bar items that take clicks themselves (for WindowChrome). */
    readonly property var interactiveItems: appTitleBar.interactive
    /** The maximise button (for WindowChrome's Snap Layouts hit test). */
    readonly property var maximizeButton: appTitleBar.maximizeButton
    /** The first page is complete (the startup animation waits for it before fading, ADR-0210). */
    readonly property bool contentReady: content.status === Loader.Ready

    Router { id: appRouter }
    // 1.7.3: another identity has its own library, queue and history, so every page is rebuilt
    // (from the start page; back/forward pointed at the previous identity's pages).
    Connections {
        target: EngineBridge
        function onIdentityChanged(degraded) {
            const here = appRouter.current.page
            const start = AppSettings.value("startup.page")
            // Settings and Themes hold nothing of the account: stay there (switching from Settings).
            appRouter.reset(here === "settings" || here === "themes" ? here : (start === "library" || start === "explore" ? start : "home"), {})
            content.active = false
            Qt.callLater(() => content.active = true)
        }
    }
    // Settings > "Start on" (7.12.4): the first page, without a history entry.
    Component.onCompleted: {
        const start = AppSettings.value("startup.page")
        if (start === "explore" || start === "library")
            appRouter.current = { page: start, props: {} }
        PlayerUi.router = appRouter // player surfaces link artists/albums through it
        // Links that came before the shell (the launch link, a second launch's) open now (ADR-0210).
        Qt.callLater(() => Desktop.routesReady())
        if (Desktop.startMinimized)
            root.appWindow.showMinimized()
        // 13.3/13.6: AI switches from settings.json (AI access is off until the user turns it on).
        Ai.aiDoesNotTrain = AppSettings.value("ai.no_training") !== false
        Ai.excludeAiFromStats = AppSettings.value("ai.exclude_from_stats") === true
        Ai.sharePlaylistNames = AppSettings.value("ai.share_playlist_names") === true
        if (AppSettings.value("ai.mcp_enabled") === true)
            Ai.setMcpEnabled(true)
    }
    // 13.5: an AI request waits in the window. In the background, a tray notice says so; it
    // only brings the window up (clicking the tray icon), it never approves.
    Connections {
        target: Ai
        function onAttentionNeeded(title, text) {
            if (!root.appWindow.active || root.appWindow.visibility === Window.Minimized || !root.appWindow.visible)
                Desktop.showNotice(title, text)
        }
    }
    // Links (9.5): pasted, from a second launch or unrecorded:// open a page here.
    Connections {
        target: Desktop
        function onOpenRoute(page, props) { appRouter.go(page, props) }
        function onToast(message) { toasts.show(message) }
    }

    // Visualizer background (UI polish 2026-11-27, ADR-0161): behind every surface, under a dark
    // acrylic tint; skinnable ("VisualizerBackground"). Paused while Now Playing covers it, off in
    // high contrast. The title bar and sidebar let it through while it is shown.
    Loader {
        id: visualizerBackdrop
        anchors.fill: parent
        z: -1
        active: AppSettings.revision >= 0 && AppSettings.value("visualizer.enabled") === true && !A11y.highContrast
        source: SkinManager.revision >= 0 ? SkinManager.componentUrl("VisualizerBackground") : ""
    }
    Binding {
        target: visualizerBackdrop.item
        property: "running"
        value: !(PlayerUi.nowPlayingOpen && !slide.running)
        when: visualizerBackdrop.item !== null
    }
    Binding { target: appTitleBar; property: "color"; value: "transparent"; when: visualizerBackdrop.status === Loader.Ready }
    Binding {
        target: sidebar.item
        property: "color"
        value: "transparent"
        when: visualizerBackdrop.status === Loader.Ready && sidebar.item !== null && ("color" in sidebar.item)
    }

    TitleBar {
        id: appTitleBar
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        router: appRouter
        chrome: root.chrome
        // A playlist or album page turns the title-bar search into its in-page search (ADR-0038).
        scope: content.item && ("searchScopeName" in content.item) ? content.item : null
        // A pasted music.youtube.com / unrecorded:// link opens its page instead of searching (9.5).
        onSearchSubmitted: (query) => { if (!Desktop.openLink(query)) appRouter.go("search", { query: query }) }
    }

    // Skinnable slots (6.7): the built-in component, or the active skin's replacement.
    /** The loaded sidebar (built-in or a skin's), untyped: a skin's may not have 	argetWidth. */
    readonly property var sidebarItem: sidebar.item
    Loader {
        id: sidebar
        anchors.left: parent.left
        anchors.top: appTitleBar.bottom
        anchors.bottom: banners.top
        width: item ? item.implicitWidth : 240
        // Reading `revision` makes the binding re-run on every skin (re)load: a bare function call wouldn't.
        source: SkinManager.revision >= 0 ? SkinManager.componentUrl("Sidebar") : ""
        // `"router" in item`, not `item.router !== undefined`: an unset `property var` reads as undefined too,
        // so the old check never handed the sidebar its router (nav clicks threw "go of undefined").
        onLoaded: if ("router" in item) item.router = appRouter
    }

    // Routed content. A route to a different page component re-creates the page (its model reloads;
    // history is cheap). Playlist and album share one component, so moving between two of them keeps
    // the item and it reloads from its new bindings (kind, sourceId, seed).
    Loader {
        id: content
        // Laid out once for the sidebar's target width, then slid by the difference while the
        // sidebar animates: a transform per frame instead of a page relayout per frame (ADR-0152).
        anchors.left: parent.left
        anchors.leftMargin: root.sidebarItem && ("targetWidth" in root.sidebarItem) ? root.sidebarItem.targetWidth : sidebar.width
        transform: Translate { x: sidebar.width - content.anchors.leftMargin }
        z: -1 // under the sidebar while it slides
        anchors.right: parent.right
        anchors.top: appTitleBar.bottom
        anchors.bottom: banners.top
        clip: true
        focus: true
        // Pages are built over several frames (ADR-0039): creating one in a single go blocked
        // the GUI thread for 400-650 ms per click (debug). PagePlaceholder answers the click meanwhile.
        asynchronous: true
        // ADR-0188: the Loader parents the page while it is still being built, so the frames of an
        // asynchronous build showed a half-made page (the heading, then rows appearing shelf by
        // shelf, a restored scroll position before its rows existed) until it snapped to opacity 0
        // for the fade below. Nothing of it shows before it is complete; PagePlaceholder covers.
        visible: status === Loader.Ready
        // Page transition (ADR-0150): the new page fades in while sliding 24 px from the side it
        // came from (right for forward, left for back). Opacity and x only: no layers.
        onLoaded: pageIn.restart()
        ParallelAnimation {
            id: pageIn
            NumberAnimation { target: content.item; property: "opacity"; from: 0; to: 1; duration: Theme.motion.page; easing.type: Easing.OutCubic }
            NumberAnimation { target: content.item; property: "x"; from: 24 * appRouter.direction; to: 0; duration: Theme.motion.page; easing.type: Easing.OutCubic }
        }
        sourceComponent: {
            switch (appRouter.current.page) {
            case "home": return homePage
            case "explore": return explorePage
            case "library": return libraryPage
            case "search": return searchPage
            case "history": return historyPage
            case "assistant": return assistantPage
            case "linerNotes": return linerNotesPage
            case "browse": return browsePage
            case "charts": return chartsPage
            case "playlist": return trackListPage
            case "album": return trackListPage
            case "artist": return artistPage
            case "themes": return themesPage
            case "settings": return settingsPage
            case "jam": return jamPage
            case "migrate": return migratePage
            case "ai": return aiPage
            }
            return homePage
        }
    }

    // The clicked card's header and skeleton rows while the page above is still being built.
    PagePlaceholder {
        anchors.fill: content
        visible: content.status !== Loader.Ready
        route: appRouter.current
    }

    Component { id: homePage; ShelfPage { router: appRouter; browseId: "FEmusic_home"; chipsFilterInPlace: true; onToast: (t) => toasts.show(t) } }
    Component { id: explorePage; ExplorePage { router: appRouter; onToast: (t) => toasts.show(t) } }
    Component { id: chartsPage; ChartsPage { router: appRouter; country: appRouter.current.props.country || ""; onToast: (t) => toasts.show(t) } }
    Component {
        id: searchPage
        SearchPage { router: appRouter; query: appRouter.current.props.query || ""; scope: appRouter.current.props.scope || "ytm"; onToast: (t) => toasts.show(t) }
    }
    Component { id: historyPage; HistoryPage { router: appRouter; onToast: (t) => toasts.show(t) } }
    Component { id: assistantPage; AssistantPage { router: appRouter; onToast: (t) => toasts.show(t) } }
    Component { id: linerNotesPage; LinerNotesPage { router: appRouter; onToast: (t) => toasts.show(t) } }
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
            seed: appRouter.current.props
            onToast: (t) => toasts.show(t)
            onGlobalSearchRequested: (text) => appTitleBar.searchGlobally(text)
        }
    }
    Component { id: libraryPage; LibraryPage { router: appRouter } }
    Component { id: themesPage; ThemesPage {} }
    Component { id: settingsPage; SettingsPage { router: appRouter } }
    Component { id: aiPage; AiPage { router: appRouter } }
    Component { id: migratePage; MigratePage { router: appRouter } }
    Connections {
        target: Migration
        function onToast(text) { toasts.show(text) }
    }
    Component { id: jamPage; JamPage { router: appRouter; joinToken: appRouter.current.props.joinToken || "" } }
    // Jam notices ("You're the DJ now", rate limits, the Jam ended) show on any page.
    Connections {
        target: Jam
        function onToast(message) { toasts.show(message) }
    }
    Connections {
        target: Connect
        function onToast(message) { toasts.show(message) }
    }
    Component {
        id: artistPage
        ArtistPage { router: appRouter; channelId: appRouter.current.props.channelId || ""; onToast: (t) => toasts.show(t) }
    }

    Column {
        id: banners
        // Full-screen lyrics cover the whole window: no banners over the card.
        visible: !PlayerUi.lyricsImmersive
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
        // 9.10.3: notify only. The button opens the GitHub release page in the browser.
        Banner {
            width: parent.width
            visible: Updates.available
            iconName: "download"
            text: qsTr("Unrecorded %1 is available.").arg(Updates.latestVersion)
            Row {
                anchors.right: parent.right
                anchors.rightMargin: Theme.spacing.s
                anchors.verticalCenter: parent.verticalCenter
                spacing: Theme.spacing.xs
                Button { text: qsTr("View release"); onClicked: Updates.openReleasePage() }
                IconButton { iconName: "close"; Accessible.name: qsTr("Dismiss"); onClicked: Updates.dismiss() }
            }
        }
    }
    // The daily update check (the engine skips it if the last one was under 24 h ago).
    Timer {
        interval: 30000 // after startup has settled
        repeat: true
        running: AppSettings.revision >= 0 && AppSettings.value("updates.check") === true
        onTriggered: { interval = 6 * 3600 * 1000; Updates.check(false) }
    }

    Loader {
        id: playerBar
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        // Not `item.visible`: an item's visible is false while its parent is hidden, so that
        // binding could never turn the bar on (it stayed hidden while playing).
        // Unrecorded Connect (ADR-0205): also while another device plays, with nothing local.
        visible: item !== null && (PlayerBridge.hasTrack || Connect.remoteActive)
        height: visible ? item.implicitHeight : 0
        // Reading `revision` makes the binding re-run on every skin (re)load: a bare function call wouldn't.
        source: SkinManager.revision >= 0 ? SkinManager.componentUrl("PlayerBar") : ""
        // `"router" in item` as for the sidebar: a skin's `property var router` reads as undefined until set.
        onLoaded: if ("router" in item) item.router = appRouter
    }

    // --- Player surfaces (7.2, 7.3, 7.13): view state lives in PlayerUi ---
    Connections {
        target: appRouter
        function onCurrentChanged() { PlayerUi.nowPlayingOpen = false }
    }
    // Now Playing and the queue are built on first open, then kept. Built at startup, their
    // hidden lists made delegates for every queue change and Now Playing fetched a palette on
    // every track change, all for views nobody was looking at (ADR-0039).
    // The surface colour slides in at once; the content pops in when built (first open only).
    Rectangle {
        id: nowPlaying
        anchors.left: parent.left
        anchors.right: parent.right
        // Slides up from the player bar; covers sidebar and content, not the title bar or player bar.
        height: banners.y - appTitleBar.height
        y: PlayerUi.nowPlayingOpen ? appTitleBar.height : root.height
        visible: PlayerUi.nowPlayingOpen || slide.running
        color: Theme.background
        Behavior on y { NumberAnimation { id: slide; duration: Theme.motion.panel; easing.type: Easing.OutQuint } }
        Loader {
            property bool everOpened: false
            anchors.fill: parent
            focus: PlayerUi.nowPlayingOpen
            active: PlayerUi.nowPlayingOpen || everOpened
            asynchronous: true
            sourceComponent: NowPlaying {}
            onLoaded: { everOpened = true; item.focus = true }
        }
    }
    Rectangle {
        id: queuePanel
        anchors.top: appTitleBar.bottom
        anchors.bottom: banners.top
        width: 380 // QueuePanel's implicitWidth
        x: PlayerUi.queueOpen ? root.width - width : root.width
        visible: PlayerUi.queueOpen || queueSlide.running
        color: Theme.surfaceRaised
        Behavior on x { NumberAnimation { id: queueSlide; duration: Theme.motion.panel; easing.type: Easing.OutQuint } }
        Loader {
            property bool everOpened: false
            anchors.fill: parent
            active: PlayerUi.queueOpen || everOpened
            asynchronous: true
            sourceComponent: QueuePanel {}
            onLoaded: everOpened = true
        }
    }
    Loader {
        id: miniPlayer
        active: PlayerUi.miniPlayerOpen
        sourceComponent: MiniPlayer { visible: true; mainWindow: root.appWindow }
    }
    Connections {
        target: PlayerBridge
        function onToast(message) { toasts.show(message) }
        function onQueueSaved(ok, message, playlistId) { toasts.show(message) }
    }
    Shortcut { sequence: "Ctrl+Shift+M"; onActivated: PlayerUi.toggleMiniPlayer() }
    Shortcut { sequence: "Ctrl+Shift+N"; onActivated: PlayerUi.toggleNowPlaying() }
    Shortcut { sequence: "Ctrl+Shift+Q"; onActivated: PlayerUi.toggleQueue() }
    Shortcut {
        sequence: "Esc"
        enabled: PlayerUi.nowPlayingOpen || PlayerUi.queueOpen
        // Innermost first: the share editor, then full-screen lyrics, then Now Playing itself.
        onActivated: {
            if (PlayerUi.lyricsShareOpen)
                PlayerUi.lyricsShareOpen = false
            else if (PlayerUi.lyricsFullScreen)
                PlayerUi.lyricsFullScreen = false
            else if (PlayerUi.nowPlayingOpen)
                PlayerUi.nowPlayingOpen = false
            else
                PlayerUi.queueOpen = false
        }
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

    // --- 7.11 context menus / 7.14 error UX ---
    // The shared TrackMenu / CardMenu / playlist picker every TrackRow and Card opens (ItemMenus).
    MenuHost {
        anchors.fill: parent
        z: 20
        router: appRouter
    }
    // Sign-in and the fallback player refuse a WebView2 runtime older than the security minimum.
    Dialog {
        id: webViewOutdatedDialog
        property string detail
        title: qsTr("Update Microsoft Edge WebView2 to sign in")
        acceptText: qsTr("OK")
        rejectText: ""
        Column {
            width: 440
            spacing: Theme.spacing.s
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                text: qsTr("Signing in and YouTube's own player need the Microsoft Edge WebView2 Runtime %1 or newer, which fixes security issues that are being exploited. Update it through Windows Update or Microsoft Edge (Settings > About Microsoft Edge), then try again.").arg(EngineBridge.webViewMinimumVersion)
            }
            Label {
                width: parent.width
                visible: webViewOutdatedDialog.detail !== ""
                wrapMode: Text.Wrap
                role: "caption"
                secondary: true
                text: webViewOutdatedDialog.detail
            }
        }
    }
    Connections {
        target: Actions
        function onToast(message) { toasts.show(message) }
    }
    Connections {
        target: AppSettings
        function onToast(message) { toasts.show(message) }
    }
    Connections {
        target: PlayerBridge
        function onPlaybackError(message, regionUnavailable) { toasts.show(message) }
        function onWebViewOutdated(detail) { webViewOutdatedDialog.detail = detail; webViewOutdatedDialog.open() }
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
        function onWebViewOutdated(requiredVersion, detail) { webViewOutdatedDialog.detail = detail; webViewOutdatedDialog.open() }
    }

    // Middle-button autoscroll over any page or list (UI polish 2026-11-27). Above the pages,
    // below toasts, dialogs and menus (those live on the overlay).
    AutoScroll {
        objectName: "autoScroll"
        anchors.fill: parent
        z: 9
    }

    // Mouse back/forward buttons (4/5) anywhere in the window.
    TapHandler {
        acceptedButtons: Qt.BackButton | Qt.ForwardButton
        onTapped: (point, button) => button === Qt.BackButton ? appRouter.back() : appRouter.forward()
    }
    Shortcut { sequences: ["Alt+Left", StandardKey.Back]; onActivated: appRouter.back() }
    Shortcut { sequences: ["Alt+Right", StandardKey.Forward]; onActivated: appRouter.forward() }
    Shortcut { sequences: ["Ctrl+L", "/"]; onActivated: appTitleBar.searchField.forceActiveFocus() }
    // Ctrl+F searches inside the open page when it has a filter; on a playlist or album the
    // title-bar field itself is that filter (ADR-0038), so it lands there.
    Shortcut {
        sequence: "Ctrl+F"
        onActivated: if (!(content.item && content.item.focusFilter && content.item.focusFilter())) appTitleBar.searchField.forceActiveFocus()
    }
    Shortcut { sequence: "F5"; onActivated: EngineBridge.syncLibrary() }
    Shortcut {
        sequence: "Space"
        // A focused button, switch, field or slider keeps Space for itself (9.8).
        enabled: !appTitleBar.searchField.activeFocus && !A11y.handlesSpace(root.appWindow.activeFocusItem)
        onActivated: PlayerBridge.togglePause()
    }

    // --- 9.8 keyboard navigation (ADR-0057) ---
    // Keyboard focus that lands off-screen scrolls into view in every enclosing list or page.
    Connections {
        target: root.appWindow
        function onActiveFocusItemChanged() { if (A11y.keyboardNavigation) A11y.ensureVisible(root.appWindow.activeFocusItem) }
    }
    // Now Playing covers the sidebar and the page: Tab stays inside it, and focus goes back
    // to the page when it closes.
    Binding { target: sidebar; property: "enabled"; value: !PlayerUi.nowPlayingOpen }
    Binding { target: content; property: "enabled"; value: !PlayerUi.nowPlayingOpen }
    Connections {
        target: PlayerUi
        function onNowPlayingOpenChanged() { if (!PlayerUi.nowPlayingOpen) content.forceActiveFocus() }
    }
    // F6 / Shift+F6 cycle the regions: title bar, sidebar, page, player bar (as in Windows apps).
    function focusRegion(step) {
        const regions = [appTitleBar, sidebar, content, playerBar].filter(r => r.visible && r.enabled)
        let at = regions.findIndex(r => root.appWindow.activeFocusItem && (r === root.appWindow.activeFocusItem || r.isAncestorOf(root.appWindow.activeFocusItem)))
        const next = regions[(at + step + regions.length) % regions.length]
        const first = next.nextItemInFocusChain(true)
        A11y.setKeyboardNavigation(true)
        if (first && next.isAncestorOf(first))
            first.forceActiveFocus(Qt.TabFocusReason)
        else
            next.forceActiveFocus(Qt.TabFocusReason)
    }
    Shortcut { sequence: "F6"; onActivated: root.focusRegion(1) }
    Shortcut { sequence: "Shift+F6"; onActivated: root.focusRegion(-1) }
    // 13.5: AI consent and pairing (above everything; Deny focused, Allow locked for 700 ms).
    ConsentDialog {}
    PairingDialog {}
}
