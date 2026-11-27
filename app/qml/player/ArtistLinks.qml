import QtQuick
import YtmDesktop

// "Artist A, Artist B · Album" where every artist with a channel id and the album are links
// through PlayerUi (Router). Plain text only: names come from YouTube and are untrusted.
Item {
    id: root
    property var track: ({})
    property bool showAlbum: true
    property int pixelSize: Theme.font.caption
    property color color: Theme.textSecondary
    readonly property var artists: track && track.artists ? track.artists : []

    implicitHeight: row.implicitHeight
    implicitWidth: row.implicitWidth
    clip: true

    Row {
        id: row
        Repeater {
            model: root.artists
            delegate: Text {
                required property var modelData
                required property int index
                readonly property bool linked: !!modelData.id
                textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
                text: (modelData.name || "") + (index < root.artists.length - 1 ? ", " : "")
                color: root.color
                font.family: Theme.fontFamily
                font.pixelSize: root.pixelSize
                font.underline: linked && hover.hovered
                Accessible.role: linked ? Accessible.Link : Accessible.StaticText
                Accessible.name: modelData.name || ""
                Accessible.onPressAction: if (linked) PlayerUi.openArtist(modelData.id, modelData.name)
                HoverHandler { id: hover; enabled: parent.linked; cursorShape: Qt.PointingHandCursor }
                TapHandler { enabled: parent.linked; onTapped: PlayerUi.openArtist(modelData.id, modelData.name) }
                // Links are Tab stops; Enter follows them (9.8).
                activeFocusOnTab: linked
                Keys.onReturnPressed: PlayerUi.openArtist(modelData.id, modelData.name)
                Keys.onEnterPressed: PlayerUi.openArtist(modelData.id, modelData.name)
                FocusRing { shown: parent.activeFocus; radius: Theme.radius.s }
            }
        }
        Text {
            textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
            visible: root.artists.length === 0
            text: root.track.artistsText || ""
            color: root.color
            font.family: Theme.fontFamily
            font.pixelSize: root.pixelSize
        }
        Text {
            id: album
            textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
            visible: root.showAlbum && (root.track.albumName || "") !== ""
            text: "  ·  " + (root.track.albumName || "")
            color: root.color
            font.family: Theme.fontFamily
            font.pixelSize: root.pixelSize
            font.underline: albumHover.hovered && !!root.track.albumId
            Accessible.role: Accessible.Link
            Accessible.name: root.track.albumName || ""
            Accessible.onPressAction: if (root.track.albumId) PlayerUi.openAlbum(root.track.albumId, root.track.albumName)
            HoverHandler { id: albumHover; enabled: !!root.track.albumId; cursorShape: Qt.PointingHandCursor }
            TapHandler { enabled: !!root.track.albumId; onTapped: PlayerUi.openAlbum(root.track.albumId, root.track.albumName) }
            activeFocusOnTab: visible && !!root.track.albumId
            Keys.onReturnPressed: PlayerUi.openAlbum(root.track.albumId, root.track.albumName)
            Keys.onEnterPressed: PlayerUi.openAlbum(root.track.albumId, root.track.albumName)
            FocusRing { shown: parent.activeFocus; radius: Theme.radius.s }
        }
    }
}
