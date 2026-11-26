import QtQuick
import YtmDesktop

// Library (6.5 slot; tabs, sorting and instant filter come in 7.6): playlists / albums / artists / subscriptions.
Item {
    id: page
    required property var router
    signal cardMenu(var card, real x, real y)

    Column {
        id: top
        x: Theme.spacing.xl
        y: Theme.spacing.l
        width: parent.width - Theme.spacing.xl * 2
        spacing: Theme.spacing.l
        Row {
            spacing: Theme.spacing.l
            Label { role: "display"; text: qsTr("Library") }
            Button {
                anchors.verticalCenter: parent.verticalCenter
                variant: "tonal"
                iconName: "download"
                text: EngineBridge.syncing ? EngineBridge.syncStatus : qsTr("Sync (F5)")
                enabled: EngineBridge.signedIn && !EngineBridge.syncing
                onClicked: EngineBridge.syncLibrary()
            }
        }
        TabBar {
            id: tabs
            width: Math.min(560, parent.width)
            model: [qsTr("Playlists"), qsTr("Albums"), qsTr("Artists"), qsTr("Subscriptions")]
        }
    }
    CardGrid {
        anchors.top: top.bottom
        anchors.topMargin: Theme.spacing.l
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Theme.spacing.xl
        anchors.rightMargin: Theme.spacing.xl
        model: LibraryModel { section: ["playlists", "albums", "artists", "subscriptions"][tabs.currentIndex] }
        onCardOpened: (c) => page.router.openCard(c)
        onCardMenu: (c, x, y) => page.cardMenu(c, x, y)
        Label {
            anchors.centerIn: parent
            visible: parent.count === 0
            secondary: true
            text: EngineBridge.signedIn ? qsTr("Nothing here yet. Sync your library to fill it.") : qsTr("Sign in to see your library.")
        }
    }
}
