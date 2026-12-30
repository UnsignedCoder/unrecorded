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
            width: parent.width
            topInset: shell.insetTop
            sideMargin: shell.sideMargin
            title: shell.currentPage ? shell.currentPage.title : ""
            showBack: nav.canGoBack
            scrolled: shell.currentPage ? shell.currentPage.scrolled : false
            titleShown: !shell.currentPage || !shell.currentPage.headerShowsTitle || shell.currentPage.scrolled
            accountName: shell.accountName
            onBackClicked: shell.goBack()
            onAvatarClicked: account.open(appBar)
        }
        // Status banners (14.6.8, the desktop's 7.14): under the top app bar, pushing the page
        // down rather than covering it. Offline, the fallback player, an update.
        Column {
            id: banners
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
            anchors.top: banners.bottom
            anchors.bottom: parent.bottom
            anchors.horizontalCenter: parent.horizontalCenter
            width: Math.min(parent.width, MTokens.contentMaxWidth)
            MPageStack { id: homeStack; objectName: "stack_home"; anchors.fill: parent; visible: nav.currentTab === 0; router: nav.homeRouter; components: shell.pageComponents; fallback: detailPage; setup: page => shell.setupPage(page) }
            MPageStack { id: searchStack; objectName: "stack_search"; anchors.fill: parent; visible: nav.currentTab === 1; router: nav.searchRouter; components: shell.pageComponents; fallback: detailPage; setup: page => shell.setupPage(page) }
            MPageStack { id: libraryStack; objectName: "stack_library"; anchors.fill: parent; visible: nav.currentTab === 2; router: nav.libraryRouter; components: shell.pageComponents; fallback: detailPage; setup: page => shell.setupPage(page) }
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
        // The player dock: the Jam / Connect pill, the mini player, snackbars above them.
        Column {
            id: dock
            anchors.bottom: parent.bottom
            anchors.bottomMargin: MTokens.miniPlayerInset
            x: pages.x + MTokens.miniPlayerInset
            width: pages.width - 2 * MTokens.miniPlayerInset
            spacing: MTokens.space.xs
            MSnackbar {
                id: snack
                width: parent.width
            }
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
                onQueueRequested: nowPlaying.open(mini)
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
        if (page.themesRequested)
            page.themesRequested.connect(() => themes.open(null))
        if (page.confirmRequested)
            page.confirmRequested.connect(request => confirm.ask(request, null))
        if (page.choiceRequested)
            page.choiceRequested.connect(request => choice.ask(request, null))
    }
    readonly property var pageComponents: ({ home: homePage, search: searchPage, library: libraryPage, settings: settingsPage,
                                             settingsSection: settingsSectionPage, themes: themesPage, history: historyPage,
                                             liner: linerNotesPage, about: aboutPage })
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


    // --- Layers above the pages ---
    MNowPlaying {
        id: nowPlaying
        objectName: "nowPlaying"
        player: shell.player
        topInset: shell.insetTop
        bottomInset: shell.insetBottom
        sideMargin: shell.sideMargin
        pull: mini.expandDrag
        onQueueRequested: shell.showToast(qsTr("The queue sheet arrives with Now Playing (14.6.4)"), "", null)
        onMenuRequested: anchor => shell.openMenuFor(shell.player.track, anchor)
    }
    MAccountSheet {
        id: account
        objectName: "accountSheet"
        topInset: shell.insetTop
        bottomInset: shell.insetBottom
        accountName: shell.accountName
        onChosen: key => shell.openAccountEntry(key)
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
    MMenuHost {
        id: menus
        anchors.fill: parent
        z: 110
        router: nav
        topInset: shell.insetTop
        bottomInset: shell.insetBottom
    }
}
