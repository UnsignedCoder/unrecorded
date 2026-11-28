import QtQml
import QtQuick
import YtmDesktop

// Library (7.6): Playlists / Songs / Albums / Artists / Subscriptions from the synced library,
// a sort menu per tab, and an instant local filter (songs through the engine's SearchEngine).
// Signed out, the page shows what the library is and a sign-in action instead.
Item {
    id: page
    required property var router
    signal cardMenu(var card, real x, real y)
    signal trackMenu(var track, real x, real y)

    readonly property var sections: ["playlists", "songs", "albums", "artists", "subscriptions"]
    // ADR-0188: the tab the page opens on is a setting (Settings > General), applied on every open.
    readonly property int defaultTab: Math.max(0, sections.indexOf(String(AppSettings.value("library.default_tab"))))
    readonly property string section: sections[tabs.selectedIndex] || "playlists"
    readonly property bool signedOut: !EngineBridge.signedIn && library.totalCount === 0
    // Sort choices per tab: [key, label].
    readonly property var sortOptions: section === "songs"
        ? [["default", qsTr("Recently added")], ["title", qsTr("Title A–Z")], ["artist", qsTr("Artist A–Z")], ["album", qsTr("Album A–Z")]]
        : section === "albums"
        ? [["default", qsTr("Recently added")], ["title", qsTr("A–Z")], ["titleDesc", qsTr("Z–A")], ["artist", qsTr("Artist A–Z")], ["year", qsTr("Newest first")]]
        : [["default", qsTr("Recently added")], ["title", qsTr("A–Z")], ["titleDesc", qsTr("Z–A")]]
    function sortLabel(key) {
        for (const o of sortOptions)
            if (o[0] === key) return o[1]
        return sortOptions[0][1]
    }

    LibraryModel {
        id: library
        section: page.section
        filter: filterField.text
        onSectionChanged: sort = "default" // options differ per tab
    }

    Column {
        id: top
        x: Theme.spacing.xl
        y: Theme.spacing.l
        width: parent.width - Theme.spacing.xl * 2
        spacing: Theme.spacing.l
        Item {
            width: parent.width
            height: Math.max(heading.implicitHeight, 40)
            Row {
                anchors.verticalCenter: parent.verticalCenter
                spacing: Theme.spacing.l
                Label { id: heading; role: "display"; text: qsTr("Library") }
                // The same sync indicator as the sidebar (ADR-0170): a ring next to the button.
                Spinner {
                    anchors.verticalCenter: parent.verticalCenter
                    visible: EngineBridge.syncing
                    size: Theme.spacing.l
                    color: Theme.textSecondary
                }
                Button {
                    anchors.verticalCenter: parent.verticalCenter
                    visible: EngineBridge.signedIn
                    variant: "tonal"
                    iconName: "download"
                    text: EngineBridge.syncing ? EngineBridge.syncStatus : qsTr("Sync (F5)")
                    enabled: !EngineBridge.syncing
                    onClicked: EngineBridge.syncLibrary()
                }
                // The Spotify migration and two-way sync (ADR-0191).
                Button {
                    objectName: "libraryMigrateButton"
                    anchors.verticalCenter: parent.verticalCenter
                    variant: "text"
                    text: qsTr("Migrate from Spotify")
                    onClicked: page.router.go("migrate", {})
                }
            }
            Row {
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                spacing: Theme.spacing.s
                visible: !page.signedOut
                SearchField {
                    id: filterField
                    width: Math.min(320, top.width * 0.35)
                    implicitHeight: 36
                    placeholderText: qsTr("Filter your library")
                    Accessible.name: qsTr("Filter your library")
                }
                Button {
                    id: sortButton
                    variant: "tonal"
                    iconName: "chevron-down"
                    text: page.sortLabel(library.sort)
                    Accessible.name: qsTr("Sort: %1").arg(text)
                    onClicked: sortMenu.popup(sortButton, 0, sortButton.height + Theme.spacing.xs)
                }
            }
        }
        TabBar {
            id: tabs
            objectName: "libraryTabs"
            width: Math.min(640, parent.width)
            model: [qsTr("Playlists"), qsTr("Songs"), qsTr("Albums"), qsTr("Artists"), qsTr("Subscriptions")]
            initialIndex: page.defaultTab
        }
    }

    ContextMenu {
        id: sortMenu
        Instantiator {
            model: page.sortOptions
            delegate: MenuItem {
                required property var modelData
                text: modelData[1]
                iconName: library.sort === modelData[0] ? "check" : ""
                onTriggered: library.sort = modelData[0]
            }
            onObjectAdded: (index, object) => sortMenu.insertItem(index, object)
            onObjectRemoved: (index, object) => sortMenu.removeItem(object)
        }
    }

    Item {
        id: body
        anchors.top: top.bottom
        anchors.topMargin: Theme.spacing.l
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Theme.spacing.xl
        anchors.rightMargin: Theme.spacing.xl

        CardGrid {
            id: grid
            anchors.fill: parent
            visible: page.section !== "songs" && !page.signedOut
            model: page.section !== "songs" ? library : null
            onCardOpened: (c) => page.router.openCard(c)
            onCardMenu: (c, x, y) => page.cardMenu(c, x, y)
        }

        ListView {
            id: songs
            anchors.fill: parent
            visible: page.section === "songs" && !page.signedOut
            model: page.section === "songs" ? library : null
            clip: true
            reuseItems: true
            boundsBehavior: Flickable.StopAtBounds
            bottomMargin: Theme.spacing.xxl
            // A sync or a like arrives as a diff (ADR-0180): songs fade in and out, the rest slide.
            add: Transition {
                NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.list; easing.type: Easing.OutCubic }
            }
            remove: Transition {
                NumberAnimation { property: "opacity"; to: 0; duration: Theme.motion.list }
            }
            displaced: Transition {
                NumberAnimation { property: "y"; duration: Theme.motion.list; easing.type: Easing.OutCubic }
                NumberAnimation { property: "opacity"; to: 1; duration: Theme.motion.list }
            }
            move: Transition {
                NumberAnimation { property: "y"; duration: Theme.motion.list; easing.type: Easing.OutCubic }
                NumberAnimation { property: "opacity"; to: 1; duration: Theme.motion.list }
            }
            header: Row {
                spacing: Theme.spacing.m
                bottomPadding: Theme.spacing.m
                visible: library.count > 0
                height: visible ? implicitHeight : 0
                Button { text: qsTr("Play"); iconName: "play"; onClicked: library.playAt(0) }
                Button { text: qsTr("Shuffle"); iconName: "shuffle"; variant: "tonal"; onClicked: library.shuffleAll() }
                Label {
                    anchors.verticalCenter: parent.verticalCenter
                    secondary: true
                    text: filterField.text.trim() !== "" ? qsTr("%1 of %2 songs").arg(library.count).arg(library.totalCount) : qsTr("%1 songs").arg(library.count)
                }
            }
            // One Tab stop for the song list; Up/Down move between rows (9.8).
            activeFocusOnTab: true
            keyNavigationEnabled: true
            Accessible.role: Accessible.List
            Accessible.name: qsTr("Songs")
            delegate: TrackRow {
                required property var model
                required property int index
                rovingFocus: true
                focus: ListView.isCurrentItem
                onActiveFocusChanged: if (activeFocus) ListView.view.currentIndex = index
                width: songs.width
                track: model
                current: PlayerBridge.videoId !== "" && PlayerBridge.videoId === model.videoId
                onPlay: library.playAt(index)
                onMenuRequested: (x, y) => page.trackMenu(library.get(index), x, y)
                onArtistClicked: (id) => page.router.go("artist", { channelId: id })
                onAlbumClicked: (id) => page.router.go("album", { browseId: id })
            }
        }

        // Signed out: say what's here and offer the way in.
        EmptyState {
            objectName: "librarySignedOut"
            anchors.centerIn: parent
            anchors.verticalCenterOffset: -48
            visible: page.signedOut
            iconName: "library"
            title: qsTr("Your library lives here")
            body: qsTr("Sign in to bring in your playlists, liked songs, saved albums, artists and subscriptions. They sync to this computer, so filtering is instant and works offline.")
            actionText: qsTr("Sign in")
            onActionClicked: EngineBridge.signIn()
        }
        // Signed in, but nothing synced yet.
        EmptyState {
            objectName: "libraryEmpty"
            anchors.centerIn: parent
            anchors.verticalCenterOffset: -48
            visible: !page.signedOut && library.totalCount === 0
            iconName: "download"
            title: EngineBridge.syncing ? qsTr("Syncing your library…") : qsTr("Nothing here yet")
            body: EngineBridge.syncing ? qsTr("Your playlists, liked songs, albums and subscriptions are on their way. You can keep listening meanwhile.")
                                       : qsTr("Your library syncs by itself after you sign in. Sync now to fetch it again.")
            actionText: EngineBridge.syncing ? "" : qsTr("Sync now")
            actionIcon: "download"
            onActionClicked: EngineBridge.syncLibrary()
        }
        // A filter that matches nothing.
        EmptyState {
            anchors.centerIn: parent
            anchors.verticalCenterOffset: -48
            visible: !page.signedOut && library.totalCount > 0 && library.count === 0
            iconName: "search"
            title: qsTr("No matches for “%1”").arg(filterField.text.trim())
            body: qsTr("Try fewer words, or search YouTube Music instead.")
            actionText: qsTr("Search YouTube Music")
            actionIcon: "search"
            onActionClicked: page.router.go("search", { query: filterField.text.trim() })
        }
    }

    Shortcut { sequence: "Ctrl+Shift+F"; onActivated: filterField.forceActiveFocus() }
}
