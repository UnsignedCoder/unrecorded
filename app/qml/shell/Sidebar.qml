import QtQuick
import YtmDesktop

// Left navigation (6.5.2): Home / Explore / Library, then the user's playlists (live from the library).
Rectangle {
    id: side
    // Not `required`: the sidebar is loaded through a skinnable Loader, which sets it after creation.
    property var router
    implicitWidth: 240
    color: Theme.background
    Accessible.role: Accessible.Pane
    Accessible.name: qsTr("Navigation")

    LibraryModel { id: playlists; section: "playlists" }

    Column {
        id: nav
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.margins: Theme.spacing.s
        spacing: 2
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
                required property var modelData
                width: nav.width
                text: modelData.label
                iconName: modelData.icon
                selected: side.router.current.page === modelData.page
                onClicked: side.router.go(modelData.page, {})
            }
        }
        Rectangle { width: nav.width; height: 1; color: Theme.divider }
        Item { width: 1; height: Theme.spacing.s }
        Label {
            leftPadding: Theme.spacing.m
            role: "caption"
            secondary: true
            text: EngineBridge.syncing ? EngineBridge.syncStatus : qsTr("Playlists")
        }
    }

    // Declared before Settings and Appearance: Tab follows declaration order (9.8).
    ListView {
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
        delegate: NavItem {
            required property string title
            required property string playlistId
            required property string subtitle
            required property int index
            rovingFocus: true
            focus: ListView.isCurrentItem
            onActiveFocusChanged: if (activeFocus) ListView.view.currentIndex = index
            width: ListView.view.width
            text: title
            secondaryText: subtitle
            selected: side.router.current.page === "playlist" && side.router.current.props.playlistId === playlistId
            onClicked: side.router.go("playlist", { playlistId: playlistId, title: title })
        }
        Label {
            anchors.horizontalCenter: parent.horizontalCenter
            visible: playlists.count === 0
            width: parent.width - 24
            wrapMode: Text.Wrap
            role: "caption"
            secondary: true
            text: EngineBridge.signedIn ? qsTr("Sync your library (F5) to see your playlists.") : qsTr("Sign in to see your playlists.")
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
        iconName: "explore"
        selected: side.router.current.page === "themes"
        onClicked: side.router.go("themes", {})
    }
}
