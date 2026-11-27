import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// "Add to playlist" dialog (plan 7.11): the user's own playlists (Actions.editablePlaylists) plus
// "New playlist". Signed out it shows a sign-in prompt instead. Call openFor(videoIds, title).
Dialog {
    id: picker
    property var videoIds: []
    property string itemTitle: ""
    /** The "already in this playlist" dialog (MenuHost sets it; it lives outside this popup). */
    property var duplicatePrompt: null

    function openFor(ids, title) {
        videoIds = ids
        itemTitle = title || ""
        newName.text = ""
        open()
    }

    /**
     * A playlist row was picked: add straight away, or ask first when some of the songs are
     * already in it (checked against the synced library, no request).
     */
    function choose(playlist) {
        const ids = picker.videoIds.slice()
        const duplicates = Actions.playlistDuplicates(playlist.playlistId, ids)
        picker.close()
        if (duplicates.length === 0) {
            Actions.addToPlaylist(playlist.playlistId, playlist.title, ids)
            return
        }
        if (picker.duplicatePrompt)
            picker.duplicatePrompt.ask(playlist, ids, duplicates, picker.itemTitle)
        else
            Actions.addToPlaylist(playlist.playlistId, playlist.title, ids) // no host to ask through (tests)
    }

    title: itemTitle !== "" ? qsTr("Add “%1” to a playlist").arg(itemTitle) : qsTr("Add to a playlist")
    acceptText: EngineBridge.signedIn ? qsTr("Create and add") : qsTr("Sign in")
    rejectText: qsTr("Cancel")
    onAccepted: {
        if (!EngineBridge.signedIn) {
            EngineBridge.signIn()
            return
        }
        if (newName.text.trim() !== "")
            Actions.createPlaylistWith(newName.text, videoIds)
    }

    Column {
        width: 420
        spacing: Theme.spacing.m

        // Signed out: playlists are account data.
        Label {
            visible: !EngineBridge.signedIn
            width: parent.width
            wrapMode: Text.Wrap
            secondary: true
            text: qsTr("Sign in to add songs to your playlists.")
        }

        ListView {
            id: list
            visible: EngineBridge.signedIn
            width: parent.width
            height: Math.min(contentHeight, 280)
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            model: Actions.editablePlaylists
            delegate: T.ItemDelegate {
                id: row
                required property var modelData
                width: list.width
                implicitHeight: 52
                hoverEnabled: true
                Accessible.name: modelData.title
                onClicked: picker.choose(modelData)
                background: Rectangle {
                    radius: Theme.radius.s
                    color: row.hovered ? Theme.hover : "transparent"
                    FocusRing { shown: row.activeFocus; radius: Theme.radius.s + 2 }
                }
                contentItem: Row {
                    spacing: Theme.spacing.m
                    Artwork { width: 40; height: 40; url: row.modelData.thumbnail || ""; sizePx: 120; radius: Theme.radius.s; anchors.verticalCenter: parent.verticalCenter }
                    Column {
                        anchors.verticalCenter: parent.verticalCenter
                        Label { text: row.modelData.title; width: list.width - 80 }
                        Label { text: row.modelData.subtitle || ""; role: "caption"; secondary: true; width: list.width - 80 }
                    }
                }
            }
        }
        Label {
            visible: EngineBridge.signedIn && list.count === 0
            width: parent.width
            wrapMode: Text.Wrap
            role: "caption"
            secondary: true
            text: EngineBridge.syncing ? qsTr("Getting your playlists…") : qsTr("No playlists of your own yet. Create one below.")
        }
        TextField {
            id: newName
            visible: EngineBridge.signedIn
            width: parent.width
            maximumLength: 150
            placeholderText: qsTr("New playlist name")
            onAccepted: picker.accept()
        }
    }
}
