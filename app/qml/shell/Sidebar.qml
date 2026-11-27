pragma ComponentBehavior: Bound
import QtQuick
import YtmDesktop

// Left navigation (6.5.2): Home / Explore / Library / History, then the user's playlists (live
// from the library), Settings and Appearance at the bottom.
// Two widths (ADR-0152): compact (icons and playlist art only, the default) and full (labels).
// The toggle at the top, or Ctrl+B, switches; the width animates (Theme.motion.panel), labels
// fade, and the page beside it reflows with it. The choice persists (`ui.sidebar.compact`).
Rectangle {
    id: side
    // Not `required`: the sidebar is loaded through a skinnable Loader, which sets it after creation.
    property var router
    /** Icon-only mode (persisted through AppSettings). */
    readonly property bool compact: AppSettings.revision >= 0 && AppSettings.value("ui.sidebar.compact") === true
    /** Widths of the two modes. */
    readonly property real compactWidth: 72
    readonly property real fullWidth: 240
    /** Switches modes and saves the choice. */
    function toggleCompact() {
        AppSettings.setValue("ui.sidebar.compact", !compact)
    }

    /** The width it is going to (not animated): the shell lays the page out for it once and slides it (ADR-0152). */
    readonly property real targetWidth: compact ? compactWidth : fullWidth
    implicitWidth: targetWidth
    Behavior on implicitWidth { NumberAnimation { duration: Theme.motion.panel; easing.type: Easing.OutCubic } }
    color: Theme.background
    clip: true
    Accessible.role: Accessible.Pane
    Accessible.name: qsTr("Navigation")

    Shortcut { sequence: "Ctrl+B"; onActivated: side.toggleCompact() }

    LibraryModel { id: playlists; section: "playlists" }

    Column {
        id: nav
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.margins: Theme.spacing.s
        spacing: 2
        // The expand / collapse button, in line with the icons below it.
        Item {
            width: nav.width
            height: 40
            IconButton {
                id: modeToggle
                objectName: "sidebarToggle"
                x: 17 - (width - iconSize) / 2 // centred on the icon column
                anchors.verticalCenter: parent.verticalCenter
                width: 36; height: 36
                iconSize: 20
                iconName: "sidebar"
                toolTip: side.compact ? qsTr("Expand sidebar (Ctrl+B)") : qsTr("Collapse sidebar (Ctrl+B)")
                onClicked: side.toggleCompact()
            }
        }
        Repeater {
            model: [
                { page: "home", label: qsTr("Home"), icon: "home" },
                { page: "explore", label: qsTr("Explore"), icon: "explore" },
                { page: "library", label: qsTr("Library"), icon: "library" },
                { page: "history", label: qsTr("History"), icon: "history" },
                { page: "linerNotes", label: qsTr("Liner Notes"), icon: "liner-notes" },
                { page: "assistant", label: qsTr("Assistant"), icon: "assistant" },
                { page: "jam", label: Jam.active ? qsTr("Jam (live)") : qsTr("Jam"), icon: "person" },
            ]
            delegate: NavItem {
                id: mainEntry
                required property var modelData
                width: nav.width
                text: mainEntry.modelData.label
                iconName: mainEntry.modelData.icon
                compact: side.compact
                selected: side.router.current.page === mainEntry.modelData.page
                onClicked: side.router.go(mainEntry.modelData.page, {})
            }
        }
        Rectangle { width: nav.width; height: 1; color: Theme.divider }
        Item { width: 1; height: Theme.spacing.s }
        // The "Playlists" heading collapses in compact mode (ADR-0152). While the library syncs it
        // shows a small ring and the stage instead (ADR-0170): never modal, automatic syncs too.
        Item {
            width: nav.width
            height: side.compact ? 0 : syncIndicator.implicitHeight
            clip: true
            Behavior on height { NumberAnimation { duration: Theme.motion.panel; easing.type: Easing.OutCubic } }
            Row {
                id: syncIndicator
                objectName: "sidebarSyncIndicator"
                leftPadding: Theme.spacing.m
                spacing: Theme.spacing.s
                opacity: side.compact ? 0 : 1
                Behavior on opacity { NumberAnimation { duration: Theme.motion.fast } }
                Accessible.role: Accessible.StatusBar
                Accessible.name: EngineBridge.syncing ? EngineBridge.syncStatus : qsTr("Playlists")
                Spinner {
                    anchors.verticalCenter: parent.verticalCenter
                    visible: EngineBridge.syncing
                    size: Theme.spacing.m
                    color: Theme.textSecondary
                }
                Label {
                    id: playlistsHeading
                    anchors.verticalCenter: parent.verticalCenter
                    role: "caption"
                    secondary: true
                    text: EngineBridge.syncing ? EngineBridge.syncStatus : qsTr("Playlists")
                }
            }
        }
    }

    // Declared before Settings and Appearance: Tab follows declaration order (9.8).
    ListView {
        id: playlistList
        anchors.top: nav.bottom
        anchors.topMargin: Theme.spacing.s
        anchors.bottom: settingsNav.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.margins: Theme.spacing.s
        clip: true
        model: playlists
        boundsBehavior: Flickable.StopAtBounds
        // One Tab stop for the playlists; Up/Down move between them (9.8).
        activeFocusOnTab: count > 0
        keyNavigationEnabled: true
        Accessible.role: Accessible.List
        Accessible.name: qsTr("Playlists")
        // A sync that adds or removes playlists animates them in and out (ADR-0150).
        add: Transition { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.motion.list } }
        displaced: Transition { NumberAnimation { property: "y"; duration: Theme.motion.list; easing.type: Easing.OutCubic } }
        delegate: NavItem {
            id: entry
            required property string title
            required property string playlistId
            required property string subtitle
            required property var model
            required property int index
            rovingFocus: true
            focus: ListView.isCurrentItem
            onActiveFocusChanged: if (activeFocus) playlistList.currentIndex = entry.index
            width: playlistList.width
            text: entry.title
            secondaryText: entry.subtitle
            compact: side.compact
            thumbnail: entry.model.thumbnail || ""
            selected: side.router.current.page === "playlist" && side.router.current.props.playlistId === entry.playlistId
            onClicked: side.router.go("playlist", { playlistId: entry.playlistId, title: entry.title })
        }
        Label {
            anchors.horizontalCenter: parent.horizontalCenter
            visible: playlists.count === 0 && !side.compact
            width: parent.width - 24
            wrapMode: Text.Wrap
            role: "caption"
            secondary: true
            text: !EngineBridge.signedIn ? qsTr("Sign in to see your playlists.")
                  : EngineBridge.syncing ? qsTr("Getting your playlists…")
                  : qsTr("No playlists yet. Press F5 to sync again.")
        }
    }

    NavItem {
        id: settingsNav
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: appearance.top
        anchors.margins: Theme.spacing.s
        anchors.bottomMargin: 0
        text: qsTr("Settings")
        iconName: "settings"
        compact: side.compact
        selected: side.router.current.page === "settings"
        onClicked: side.router.go("settings", {})
    }

    NavItem {
        id: appearance
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: Theme.spacing.s
        text: qsTr("Appearance")
        iconName: "palette"
        compact: side.compact
        selected: side.router.current.page === "themes"
        onClicked: side.router.go("themes", {})
    }
}
