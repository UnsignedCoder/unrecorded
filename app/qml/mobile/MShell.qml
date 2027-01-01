import QtQuick
import YtmDesktop

// The phone shell (14.5.2, MOBILE_UX.md "Navigation model"): three tabs with their own back
// stacks (MNavigator, MPageStack), a bottom navigation bar on compact widths and a rail from
// medium up, the top app bar with the avatar, the mini player docked above the bar, the
// Jam / Connect pill, snackbars, and the sheet layer. It draws edge to edge: the system insets
// (status bar, gesture area, a cutout) are properties the platform feeds (MobilePlatform; the
// preview and tests simulate them) and the larger of those and the window's own safe area wins.
//
// Back (the system Back key, Escape on the desktop): the top sheet or Now Playing, then the
// tab's stack, then the Home tab, then leave (the app goes to the background, ADR-0284).
FocusScope {
    id: shell
    /** The player the mini player and Now Playing show (MPlayerSource, or the preview's stand-in). */
    property var player: MPlayerSource {}
    /** Made-up page content (the preview); the real pages arrive with 14.6. */
    property var demo: MDemoContent {}
    property string accountName: ""
    /** Offline (EngineBridge.online); the preview and tests can set it. Drives the banner (14.6.8). */
    property bool offline: !EngineBridge.online

    readonly property string sizeClass: MTokens.sizeClass(width)
    readonly property bool compact: sizeClass === "compact"
    /** Navigation bar on compact widths, the rail from medium up (and in compact-height landscape). */
    readonly property bool useRail: !compact || height < MTokens.compactMaxHeight
    readonly property real sideMargin: MTokens.margin(sizeClass)

    readonly property real insetTop: Math.max(MobilePlatform.insetTop, SafeArea.margins.top)
    readonly property real insetBottom: Math.max(MobilePlatform.insetBottom, SafeArea.margins.bottom)
    readonly property real insetLeft: Math.max(MobilePlatform.insetLeft, SafeArea.margins.left)
    readonly property real insetRight: Math.max(MobilePlatform.insetRight, SafeArea.margins.right)

    readonly property alias navigator: nav
    readonly property alias snackbar: snack
    readonly property alias menuHost: menus
    readonly property alias nowPlaying: nowPlaying
    readonly property alias queueSheet: queue
    readonly property alias accountSheet: account
    readonly property alias themeSheet: themes
    readonly property alias confirmSheet: confirm
    readonly property alias choiceSheet: choice
    readonly property alias offlineBanner: offlineBanner
    readonly property alias miniPlayer: mini
    readonly property MPageStack currentStack: stacks[nav.currentTab]
    readonly property var stacks: [homeStack, searchStack, libraryStack]
    readonly property MPage currentPage: currentStack ? currentStack.topPage : null
    /** Where the next predictive back gesture goes: an overlay or the pages. */
    property var backTarget: null

    readonly property var destinations: [
        { name: "home", label: qsTr("Home"), icon: "home" },
        { name: "search", label: qsTr("Search"), icon: "search" },
        { name: "library", label: qsTr("Library"), icon: "library" }
    ]

    /** One Back press. Returns what it did: "overlay", "page", "tab" or "leave". */
    function goBack() {
        if (MOverlays.closeTop())
            return "overlay"
        if (currentPage && currentPage.handleBack()) // e.g. Search clears its query first
            return "page"
        return nav.back()
    }
    /** A snackbar (with an optional action, e.g. Undo). `action` is a function, or
     *  { run, dismissed } when the page needs to know the snackbar went without it (a deferred
     *  delete commits then, 14.6.6). */
    function showToast(text, actionText, action) {
        if (action && typeof action === "object")
            snack.show(text, actionText || "", action.run || null, 0, action.dismissed || null)
        else
            snack.show(text, actionText || "", action || null)
    }
    function openMenuFor(item, anchor) {
        if (item && item.kind)
            menus.openCard(item, anchor, 0, 0)
        else
            menus.openTrack(item, anchor, 0, 0, null)
    }
    function openAccountEntry(key) {
        switch (key) {
        case "themes":
            account.dismiss()
            themes.open(appBar)
            return
        case "settings":
        case "history":
        case "liner":
        case "jam":
        case "devices":
            account.dismiss()
            nav.go(key, { title: { settings: qsTr("Settings"), history: qsTr("History"), liner: qsTr("Liner Notes"), jam: qsTr("Jam"), devices: qsTr("Devices") }[key] })
            return
        }
    }

    /**
     * ⋮ on an account in the account sheet (14.4.2): make it the default (1.7.4: the account
     * Unrecorded opens at every start) or clear that, and remove it from Unrecorded (after a confirm).
     */
    function openAccountActions(row, anchor) {
        const a = account.accounts[row]
        if (!a)
            return
        const options = []
        if (a.isDefault === true)
            options.push({ value: "clearDefault", label: qsTr("Clear default"), description: qsTr("Unrecorded opens the account you used last.") })
        else if (a.canBeDefault === true)
            options.push({ value: "setDefault", label: qsTr("Set as default"), description: qsTr("Unrecorded opens %1 at every start while it is signed in.").arg(a.name) })
        if (a.canRemove === true)
            options.push({ value: "remove", label: qsTr("Remove from Unrecorded"), description: qsTr("Its library copy, queue and history on this phone are deleted.") })
        if (options.length === 0)
            return
        choice.ask({
            title: a.name,
            options: options,
            value: "",
            onChosen: value => {
                if (value === "setDefault")
                    EngineBridge.setDefaultAccount(row)
                else if (value === "clearDefault")
                    EngineBridge.clearDefaultAccount()
                else if (value === "remove")
                    confirm.ask({
                        title: qsTr("Remove %1?").arg(a.name),
                        body: qsTr("%1 leaves Unrecorded: it won't be in the account list, and its library copy, queue and listening history on this phone are deleted. You stay in the account you're using.\n\nGoogle can't sign out of a single account, so it stays signed in to this phone's session until you sign out of all accounts. You can add it back from the account list.").arg(a.name),
                        acceptText: qsTr("Remove"),
                        destructive: true,
                        onAccepted: () => EngineBridge.removeAccount(row)
                    }, anchor)
            }
        }, anchor)
    }

    focus: true
    Accessible.role: Accessible.Pane
    Accessible.name: qsTr("Unrecorded")

    MNavigator {
        id: nav
        onScrollToTopRequested: if (shell.currentPage) shell.currentPage.scrollToTop()
        onLeaveRequested: MobilePlatform.moveTaskToBack()
    }
    Component.onCompleted: PlayerUi.router = nav

    Shortcut {
        sequences: ["Back", "Esc"]
        context: Qt.WindowShortcut
        onActivated: shell.goBack()
    }

    // --- Predictive back (Android 13+; MobilePlatform relays the system gesture) ---
    Connections {
        target: MobilePlatform
        function onBackGestureStarted(fromLeftEdge) {
            const overlay = MOverlays.top
            if (overlay) {
                shell.backTarget = overlay
            } else if (nav.backTarget() === "page") {
                shell.currentStack.backFromLeft = fromLeftEdge
                shell.backTarget = shell.currentStack
            } else {
                shell.backTarget = null // Home tab or leaving: the system's own animation
            }
        }
        function onBackGestureProgressed(progress) {
            if (shell.backTarget)
                shell.backTarget.backProgress = Math.max(0, Math.min(1, progress))
        }
        function onBackGestureCancelled() {
            const target = shell.backTarget
            shell.backTarget = null
            if (!target)
                return
            if (target.cancelBack)
                target.cancelBack()
            else
                target.backProgress = 0
        }
    }

    // --- Engine notices as snackbars ---
    Connections { target: Actions; function onToast(message) { snack.show(message, "", null) } }
    Connections { target: Jam; function onToast(message) { snack.show(message, "", null) } }
    Connections { target: Connect; function onToast(message) { snack.show(message, "", null) } }
    Connections { target: EngineBridge; function onToast(message) { snack.show(message, "", null) } }
    Connections { target: AppSettings; function onToast(message) { snack.show(message, "", null) } }
    Connections {
        target: PlayerBridge
        function onToast(message) { snack.show(message, "", null) }
        function onPlaybackError(message, regionUnavailable) { snack.show(message, "", null) }
    }

    Rectangle {
        anchors.fill: parent
        color: Theme.background
    }

    // --- Navigation: rail (medium and up) or bar (compact) ---
    MNavRail {
        id: rail
        objectName: "navRail"
        visible: shell.useRail
        height: parent.height
        topInset: shell.insetTop
        leftInset: shell.insetLeft
        bottomInset: shell.insetBottom
        items: shell.destinations
        currentIndex: nav.currentTab
        onSelected: index => shell.selectTab(index)
    }
    MNavBar {
        id: bar
        objectName: "navBar"
        visible: !shell.useRail
        width: parent.width
        anchors.bottom: parent.bottom
        bottomInset: shell.insetBottom
        items: shell.destinations
        currentIndex: nav.currentTab
        onSelected: index => shell.selectTab(index)
    }
    function selectTab(index) {
        const page = currentPage
        const atTop = !page || !page.flickable || page.flickable.contentY <= page.flickable.originY + 1
        MobilePlatform.haptic("virtualKey")
        nav.selectTab(index, atTop)
    }

    // --- Content column: top app bar, pages, the player dock ---
    Item {
        id: content
        anchors.left: shell.useRail ? rail.right : parent.left
        anchors.right: parent.right
        anchors.rightMargin: shell.insetRight
        anchors.leftMargin: shell.useRail ? 0 : shell.insetLeft
        anchors.top: parent.top
        anchors.bottom: shell.useRail ? parent.bottom : bar.top
        anchors.bottomMargin: shell.useRail ? shell.insetBottom : 0

        MTopAppBar {
            id: appBar
            objectName: "topAppBar"
            z: 1 // over the pages: immersive ones draw under it (ADR-0307)
            width: parent.width
            topInset: shell.insetTop
            sideMargin: shell.sideMargin
            title: shell.currentPage ? shell.currentPage.title : ""
            showBack: nav.canGoBack
            readonly property bool immersive: shell.currentPage ? shell.currentPage.immersive : false
            overContent: immersive
            scrolled: shell.currentPage ? (immersive ? shell.currentPage.headerCollapsed : shell.currentPage.scrolled) : false
            titleShown: !shell.currentPage || !shell.currentPage.headerShowsTitle || shell.currentPage.headerCollapsed
            accountName: shell.accountName
            onBackClicked: shell.goBack()
            onAvatarClicked: account.open(appBar)
        }
        // Status banners (14.6.8, the desktop's 7.14): under the top app bar, pushing the page
        // down rather than covering it. Offline, the fallback player, an update.
        Column {
            id: banners
            z: 1 // above immersive pages, which start at the top
            anchors.top: appBar.bottom
            width: parent.width
            MBanner {
                id: offlineBanner
                objectName: "offlineBanner"
                shown: shell.offline
                sideMargin: shell.sideMargin
                iconName: "offline"
                text: qsTr("You're offline. Downloaded music still plays.")
            }
            MBanner {
                objectName: "fallbackBanner"
                shown: EngineBridge.showFallbackBanner && !shell.offline
                sideMargin: shell.sideMargin
                iconName: "radio"
                text: qsTr("Playing through YouTube's own player: native streaming is unavailable right now.")
            }
            MBanner {
                objectName: "updateBanner"
                shown: Updates.available
                sideMargin: shell.sideMargin
                iconName: "download"
                text: qsTr("Unrecorded %1 is available.").arg(Updates.latestVersion)
                actionText: qsTr("View")
                dismissible: true
                onActionClicked: Updates.openReleasePage()
                onDismissed: Updates.dismiss()
            }
        }
        // Pages: centred and capped on wide windows.
        Item {
            id: pages
            // Under the top app bar and the banners: each page starts below them unless it is immersive (MPageStack).
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.horizontalCenter: parent.horizontalCenter
            width: Math.min(parent.width, MTokens.contentMaxWidth)
            MPageStack { id: homeStack; objectName: "stack_home"; anchors.fill: parent; visible: nav.currentTab === 0; router: nav.homeRouter; components: shell.pageComponents; fallback: detailPage; setup: page => shell.setupPage(page); topClearance: appBar.height + banners.height }
            MPageStack { id: searchStack; objectName: "stack_search"; anchors.fill: parent; visible: nav.currentTab === 1; router: nav.searchRouter; components: shell.pageComponents; fallback: detailPage; setup: page => shell.setupPage(page); topClearance: appBar.height + banners.height }
            MPageStack { id: libraryStack; objectName: "stack_library"; anchors.fill: parent; visible: nav.currentTab === 2; router: nav.libraryRouter; components: shell.pageComponents; fallback: detailPage; setup: page => shell.setupPage(page); topClearance: appBar.height + banners.height }
        }

        // Behind the mini player: the page fades out instead of peeking through the gap between
        // the mini player and the navigation bar.
        Rectangle {
            id: scrim
            visible: mini.visible
            anchors.bottom: parent.bottom
            width: parent.width
            // Opaque from just above the mini player's top edge, so nothing shows beside it.
            readonly property real fade: MTokens.space.xl
            height: fade + mini.height + MTokens.miniPlayerInset + MTokens.space.xs
            Accessible.ignored: true
            gradient: Gradient {
                GradientStop { position: 0; color: Qt.alpha(Theme.background, 0) }
                GradientStop { position: scrim.fade / Math.max(1, scrim.height); color: Theme.background }
            }
        }
        // The player dock: the Jam / Connect pill and the mini player (snackbars float above it).
        Column {
            id: dock
            anchors.bottom: parent.bottom
            anchors.bottomMargin: MTokens.miniPlayerInset
            x: pages.x + MTokens.miniPlayerInset
            width: pages.width - 2 * MTokens.miniPlayerInset
            spacing: MTokens.space.xs
            MSessionPill {
                id: pill
                objectName: "sessionPill"
                anchors.horizontalCenter: parent.horizontalCenter
                onClicked: nav.go(kind === "jam" ? "jam" : "devices", { title: kind === "jam" ? qsTr("Jam") : qsTr("Devices") })
            }
            MMiniPlayer {
                id: mini
                objectName: "miniPlayer"
                width: parent.width
                player: shell.player
                onExpandRequested: nowPlaying.open(mini)
                onQueueRequested: queue.openAt(mini)
                onMenuRequested: anchor => shell.openMenuFor(shell.player.track, anchor)
                onDismissRequested: {
                    const p = shell.player
                    p.dismiss()
                    if (typeof p.restore === "function")
                        snack.show(qsTr("Player closed"), qsTr("Undo"), () => p.restore())
                }
            }
        }
    }
    /** Space a page keeps free at its end so its last item clears the dock. */
    readonly property real bottomClearance: (mini.visible ? mini.height + MTokens.miniPlayerInset * 2 : MTokens.space.l)
                                            + (pill.visible ? pill.height : 0)

    function setupPage(page) {
        page.nav = nav
        page.demo = Qt.binding(() => shell.demo)
        page.bottomClearance = Qt.binding(() => shell.bottomClearance)
        page.sideMargin = Qt.binding(() => shell.sideMargin)
        page.sizeClass = Qt.binding(() => shell.sizeClass)
        page.toast.connect(shell.showToast)
        page.menuRequested.connect(shell.openMenuFor)
        page.playRequested.connect(shell.playTracks)
        if (page.themesRequested)
            page.themesRequested.connect(() => themes.open(null))
        if (page.confirmRequested)
            page.confirmRequested.connect(request => confirm.ask(request, null))
        if (page.choiceRequested)
            page.choiceRequested.connect(request => choice.ask(request, null))
    }
    /** Plays a list of track maps from `index` (a shelf, a search result). */
    function playTracks(tracks, index, context) {
        if (!tracks || tracks.length === 0)
            return
        if (player.playTracks)
            player.playTracks(tracks, index, context)
        else
            showToast(qsTr("Playing %1").arg(tracks[Math.max(0, index)].title || ""), "", null)
    }
    readonly property var pageComponents: ({ home: homePage, search: searchPage, library: libraryPage, settings: settingsPage,
                                             browse: browsePage, charts: browsePage, seeall: seeAllPage,
                                             album: collectionPage, playlist: collectionPage, artist: artistPage,
                                             settingsSection: settingsSectionPage, themes: themesPage, history: historyPage,
                                             liner: linerNotesPage, about: aboutPage })
    Component { id: browsePage; MBrowsePage {} }
    Component { id: homePage; MHomePage {} }
    Component { id: searchPage; MSearchPage {} }
    Component { id: libraryPage; MLibraryPage {} }
    Component { id: settingsPage; MSettingsPage {} }
    Component { id: settingsSectionPage; MSettingsSectionPage {} }
    Component { id: themesPage; MThemesPage {} }
    Component { id: historyPage; MHistoryPage {} }
    Component { id: linerNotesPage; MLinerNotesPage {} }
    Component { id: aboutPage; MAboutPage {} }
    Component { id: detailPage; MDetailPage {} }
    Component { id: collectionPage; MCollectionPage {} }
    Component { id: artistPage; MArtistPage {} }
    Component { id: seeAllPage; MSeeAllPage {} }


    // --- Layers above the pages ---
    MNowPlaying {
        id: nowPlaying
        objectName: "nowPlaying"
        player: shell.player
        topInset: shell.insetTop
        bottomInset: shell.insetBottom
        sideMargin: shell.sideMargin
        pull: mini.expandDrag
        onQueueRequested: origin => queue.openAt(origin)
        // Now Playing's ⋮ also offers the sleep timer (14.8.3).
        onMenuRequested: anchor => menus.openTrack(shell.player.track, anchor, 0, 0, { sleepTimer: () => sleepTimer.open(anchor) })
        onSleepTimerRequested: anchor => sleepTimer.open(anchor)
        onContextRequested: shell.openPlayingFrom()
        onSessionRequested: kind => {
            nowPlaying.dismiss()
            nav.go(kind === "jam" ? "jam" : "devices", { title: kind === "jam" ? qsTr("Jam") : qsTr("Devices") })
        }
    }
    MQueueSheet {
        id: queue
        objectName: "queueSheet"
        player: shell.player
        topInset: shell.insetTop
        bottomInset: shell.insetBottom
        onToast: (text, actionText, action) => shell.showToast(text, actionText, action)
        onContextRequested: shell.openPlayingFrom()
        onMenuRequested: (track, anchor) => shell.openMenuFor(track, anchor)
    }
    /** "Playing from …": the player and the queue step aside for the album / playlist page. */
    function openPlayingFrom() {
        queue.dismiss()
        nowPlaying.dismiss()
        shell.player.openContext()
    }
    // Snackbars float above the dock, or above everything when a player layer or sheet is up
    // (an Undo from the queue sheet has to show over it).
    MSnackbar {
        id: snack
        z: 105
        readonly property bool overLayer: MOverlays.top !== null
        x: overLayer ? (parent.width - width) / 2 : content.x + dock.x
        width: overLayer ? Math.min(parent.width - 2 * shell.sideMargin, MTokens.sheetMaxWidth) : dock.width
        y: (overLayer ? parent.height - shell.insetBottom - MTokens.space.l : content.y + dock.y - MTokens.space.xs) - height
    }
    MAccountSheet {
        id: account
        objectName: "accountSheet"
        topInset: shell.insetTop
        bottomInset: shell.insetBottom
        accountName: shell.accountName
        onChosen: key => shell.openAccountEntry(key)
        onSwitchRequested: row => { account.dismiss(); EngineBridge.switchAccount(row) }
        onAccountActionsRequested: (row, anchor) => shell.openAccountActions(row, anchor)
        onSignInRequested: { account.dismiss(); EngineBridge.signIn() }
        onAddAccountRequested: { account.dismiss(); EngineBridge.addAccount() }
        onImportCookiesRequested: { account.dismiss(); EngineBridge.importCookies() }
        onRestoreRequested: row => EngineBridge.restoreAccount(row)
    }
    MThemeSheet {
        id: themes
        objectName: "themeSheet"
        topInset: shell.insetTop
        bottomInset: shell.insetBottom
    }
    MConfirmSheet {
        id: confirm
        topInset: shell.insetTop
        bottomInset: shell.insetBottom
    }
    MChoiceSheet {
        id: choice
        topInset: shell.insetTop
        bottomInset: shell.insetBottom
    }
    // Links and shared text from other apps (14.2.4): pages at once, sheets for anything that acts.
    MLinkIntake { id: linkIntake; objectName: "linkIntake"; shell: shell }
    MSleepTimerSheet {
        id: sleepTimer
        player: shell.player
        topInset: shell.insetTop
        bottomInset: shell.insetBottom
    }
    MMenuHost {
        id: menus
        anchors.fill: parent
        z: 110
        router: nav
        topInset: shell.insetTop
        bottomInset: shell.insetBottom
        fixtures: shell.demo ? shell.demo.library || null : null
        onToast: (text, actionText, action) => shell.showToast(text, actionText, action)
    }
}
