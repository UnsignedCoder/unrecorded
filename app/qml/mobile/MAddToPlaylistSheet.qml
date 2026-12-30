import QtQuick
import YtmDesktop

// "Add to playlist" on a phone (14.6, ADR-0309): a bottom sheet with a "New playlist" row and
// the playlists you can add to. Tapping one adds the songs and closes the sheet; a snackbar
// confirms with a View action that opens the playlist. If some of the songs are already there
// the sheet asks first (Add anyway, Add only the new ones, Cancel) instead of a second dialog.
// "New playlist" turns the row into a name field and a Create button. Signed out, it says so
// and offers Sign in.
//
// The playlists come from Actions.editablePlaylists, or from the preview's fixtures.
MBottomSheet {
    id: sheet
    /** MLibraryFixtures in the preview and tests; null in the app. */
    property var fixtures: null
    /** The shell's navigator (go) for the snackbar's View action. */
    property var router: null
    /** The video ids being added, and what they are called (the heading). */
    property var videoIds: []
    property string itemTitle: ""
    /** "list", "create" or "duplicates". */
    property string mode: "list"
    /** The playlist waiting on the duplicates question, and the ids already in it. */
    property var pending: null
    property var duplicates: []
    /** The name field (it lives in the list's header, so it registers itself). */
    property Item nameField: null

    readonly property bool signedIn: fixtures ? fixtures.signedIn : EngineBridge.signedIn
    readonly property var playlists: fixtures ? fixtures.editablePlaylists : Actions.editablePlaylists
    readonly property int newCount: videoIds.length - duplicates.length

    /** A confirmation for the shell's snackbar: text, action label, action. */
    signal toast(string text, string actionText, var action)

    title: qsTr("Save to playlist")
    fillsHeight: true

    /** Opens the sheet for `ids` (one song, or a whole album) called `name`. */
    function openFor(ids, name, origin) {
        videoIds = (ids || []).filter(id => typeof id === "string" && id !== "")
        itemTitle = name || ""
        mode = "list"
        pending = null
        duplicates = []
        if (nameField)
            nameField.text = ""
        open(origin || null)
    }
    /** Opens straight into "New playlist" (the Library's New playlist button: no songs yet). */
    function openCreate(origin) {
        openFor([], "", origin)
        startCreate()
    }
    function startCreate() {
        mode = "create"
        if (!nameField)
            return
        nameField.text = ""
        Qt.callLater(() => { if (sheet.nameField) sheet.nameField.input.forceActiveFocus() })
    }
    function duplicatesIn(playlistId) {
        if (videoIds.length === 0)
            return []
        return fixtures ? fixtures.playlistDuplicates(playlistId, videoIds) : Actions.playlistDuplicates(playlistId, videoIds)
    }
    /** A playlist row was tapped. */
    function choose(playlist) {
        if (videoIds.length === 0)
            return
        const dups = duplicatesIn(playlist.playlistId)
        if (dups.length > 0) {
            pending = playlist
            duplicates = dups
            mode = "duplicates"
            return
        }
        commit(playlist, videoIds)
    }
    /** The duplicates question: "all", "new" or "" (cancel). */
    function resolveDuplicates(choice) {
        const p = pending
        const ids = choice === "new" ? videoIds.filter(id => duplicates.indexOf(id) < 0) : videoIds
        pending = null
        duplicates = []
        mode = "list"
        if (choice === "" || !p || ids.length === 0)
            return
        commit(p, ids)
    }
    function commit(playlist, ids) {
        if (fixtures)
            fixtures.addToPlaylist(playlist.playlistId, playlist.title, ids)
        else
            Actions.addToPlaylist(playlist.playlistId, playlist.title, ids)
        dismiss()
        // Optimistic, like the desktop: an error arrives later as its own toast and replaces this.
        const r = router
        sheet.toast(ids.length > 1 ? qsTr("Added %1 songs to %2").arg(ids.length).arg(playlist.title) : qsTr("Added to %1").arg(playlist.title),
                    qsTr("View"), () => { if (r) r.go("playlist", { playlistId: playlist.playlistId, title: playlist.title }) })
    }
    function create() {
        const name = nameField ? nameField.text.trim() : ""
        if (name === "")
            return
        if (fixtures)
            fixtures.createPlaylistWith(name, videoIds)
        else
            Actions.createPlaylistWith(name, videoIds)
        dismiss()
        sheet.toast(videoIds.length > 0 ? qsTr("Saved to new playlist %1").arg(name) : qsTr("Creating playlist %1").arg(name), "", null)
    }

    Item {
        width: sheet.contentArea.width
        height: sheet.contentArea.height
        ListView {
            id: list
            objectName: "addToPlaylistList"
            anchors.fill: parent
            clip: true
            model: sheet.signedIn && sheet.mode === "list" ? sheet.playlists : []
            boundsBehavior: Flickable.StopAtBounds
            Accessible.role: Accessible.List
            Accessible.name: qsTr("Playlists")
            header: Column {
                width: list.width
                // The heading: what is being saved.
                Column {
                    x: MTokens.space.xl
                    width: parent.width - 2 * MTokens.space.xl
                    bottomPadding: MTokens.space.s
                    MText {
                        width: parent.width
                        role: "titleSmall"
                        text: sheet.title
                        wrapMode: Text.Wrap
                        Accessible.role: Accessible.Heading
                        Accessible.name: text
                        Accessible.ignored: false
                    }
                    MText {
                        width: parent.width
                        visible: sheet.itemTitle !== ""
                        role: "body"
                        secondary: true
                        text: sheet.itemTitle
                        wrapMode: Text.Wrap
                        maximumLineCount: 2
                    }
                }
                // Signed out.
                MEmptyState {
                    width: parent.width
                    visible: !sheet.signedIn
                    iconName: "playlist-add"
                    title: qsTr("Sign in to save to playlists")
                    body: qsTr("Your playlists live in your account.")
                    actionText: qsTr("Sign in")
                    onActionClicked: { sheet.dismiss(); EngineBridge.signIn() }
                }
                // New playlist: a row, or the name field once tapped.
                MListRow {
                    objectName: "newPlaylistRow"
                    width: parent.width
                    visible: sheet.signedIn && sheet.mode === "list"
                    size: "song"
                    leading: "icon"
                    iconName: "add"
                    title: qsTr("New playlist")
                    showMore: false
                    onClicked: sheet.startCreate()
                }
                Column {
                    objectName: "newPlaylistForm"
                    x: MTokens.space.xl
                    width: parent.width - 2 * MTokens.space.xl
                    visible: sheet.signedIn && sheet.mode === "create"
                    spacing: MTokens.space.m
                    topPadding: MTokens.space.s
                    bottomPadding: MTokens.space.l
                    MTextField {
                        id: newName
                        objectName: "newPlaylistName"
                        width: parent.width
                        label: qsTr("New playlist")
                        placeholder: qsTr("Name")
                        onAccepted: sheet.create()
                        Component.onCompleted: sheet.nameField = newName
                    }
                    MText {
                        width: parent.width
                        role: "caption"
                        secondary: true
                        text: qsTr("New playlists are private. You can change that later.")
                        wrapMode: Text.Wrap
                    }
                    Flow {
                        width: parent.width
                        spacing: MTokens.space.s
                        layoutDirection: Qt.RightToLeft
                        MButton {
                            objectName: "newPlaylistCreate"
                            text: qsTr("Create")
                            enabled: newName.text.trim() !== ""
                            onClicked: sheet.create()
                        }
                        MButton {
                            variant: "text"
                            text: qsTr("Cancel")
                            onClicked: {
                                if (sheet.videoIds.length > 0)
                                    sheet.mode = "list"
                                else
                                    sheet.dismiss()
                            }
                        }
                    }
                }
                // Already there: ask.
                Column {
                    objectName: "duplicatesPanel"
                    x: MTokens.space.xl
                    width: parent.width - 2 * MTokens.space.xl
                    visible: sheet.mode === "duplicates"
                    spacing: MTokens.space.m
                    topPadding: MTokens.space.s
                    bottomPadding: MTokens.space.l
                    MText {
                        width: parent.width
                        role: "body"
                        wrapMode: Text.Wrap
                        text: !sheet.pending ? ""
                              : sheet.videoIds.length === 1 ? qsTr("This song is already in %1.").arg(sheet.pending.title)
                              : sheet.newCount === 0 ? qsTr("All %1 songs are already in %2.").arg(sheet.videoIds.length).arg(sheet.pending.title)
                              : qsTr("%1 of these %2 songs are already in %3.").arg(sheet.duplicates.length).arg(sheet.videoIds.length).arg(sheet.pending.title)
                        Accessible.role: Accessible.StaticText
                        Accessible.name: text
                        Accessible.ignored: false
                    }
                    Flow {
                        width: parent.width
                        spacing: MTokens.space.s
                        layoutDirection: Qt.RightToLeft
                        MButton {
                            objectName: "duplicatesAddNew"
                            visible: sheet.newCount > 0
                            text: qsTr("Add only new")
                            onClicked: sheet.resolveDuplicates("new")
                        }
                        MButton {
                            objectName: "duplicatesAddAll"
                            variant: sheet.newCount > 0 ? "text" : "filled"
                            text: qsTr("Add anyway")
                            onClicked: sheet.resolveDuplicates("all")
                        }
                        MButton {
                            variant: "text"
                            text: qsTr("Cancel")
                            onClicked: sheet.resolveDuplicates("")
                        }
                    }
                }
                MText {
                    x: MTokens.space.xl
                    width: parent.width - 2 * MTokens.space.xl
                    visible: sheet.signedIn && sheet.mode === "list" && sheet.playlists.length === 0
                    topPadding: MTokens.space.l
                    role: "body"
                    secondary: true
                    wrapMode: Text.Wrap
                    text: qsTr("No playlists of yours yet. Make one with New playlist.")
                }
            }
            delegate: MListRow {
                required property var modelData
                required property int index
                objectName: "playlistRow_" + index
                width: list.width
                size: "song"
                kindLabel: qsTr("Playlist")
                title: modelData.title || ""
                subtitle: modelData.subtitle || ""
                artworkUrl: modelData.thumbnail || ""
                artworkTint: modelData.tint || Theme.surface
                showMore: false
                onClicked: sheet.choose(modelData)
            }
        }
    }
}
