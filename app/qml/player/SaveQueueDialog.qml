import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// "Save queue as playlist" (7.3): asks for a title and creates a private playlist with the
// queue's songs. Signed out, it explains that this needs sign-in and offers to sign in.
Dialog {
    id: dialog
    title: EngineBridge.signedIn ? qsTr("Save queue as playlist") : qsTr("Sign in to save playlists")
    acceptText: EngineBridge.signedIn ? (PlayerBridge.savingQueue ? qsTr("Saving…") : qsTr("Save")) : qsTr("Sign in")
    onAboutToShow: name.text = qsTr("Queue %1").arg(new Date().toLocaleDateString(Qt.locale(), Locale.ShortFormat))
    onAccepted: {
        if (!EngineBridge.signedIn) { EngineBridge.signIn(); return }
        PlayerBridge.saveQueueAsPlaylist(name.text)
    }

    Column {
        width: 420
        spacing: Theme.spacing.m
        Label {
            width: parent.width
            wrapMode: Text.Wrap
            secondary: true
            text: EngineBridge.signedIn
                  ? qsTr("Creates a private playlist in your library with the %n song(s) in the queue.", "", PlayerBridge.queueLength)
                  : qsTr("Playlists live in your YouTube Music account, so saving the queue needs you to be signed in.")
        }
        T.TextField {
            id: name
            visible: EngineBridge.signedIn
            width: parent.width
            implicitHeight: 40
            leftPadding: Theme.spacing.m
            rightPadding: Theme.spacing.m
            verticalAlignment: TextInput.AlignVCenter
            color: Theme.textPrimary
            selectionColor: Theme.accent
            selectedTextColor: Theme.accentText
            font.family: Theme.fontFamily
            font.pixelSize: Theme.font.body
            maximumLength: 150
            selectByMouse: true
            Accessible.name: qsTr("Playlist title")
            onAccepted: dialog.accept()
            background: Rectangle {
                radius: Theme.radius.m
                color: Theme.surface
                border.width: 1
                border.color: name.activeFocus ? Theme.accent : Theme.divider
            }
        }
    }
}
