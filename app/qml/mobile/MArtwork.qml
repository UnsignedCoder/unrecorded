import QtQuick
import YtmDesktop

// Artwork on the phone (14.5.4): the desktop's cached Artwork when there is a URL, else a quiet
// tile in `tint` with a glyph (a track with no art, the preview's demo content). Decorative:
// the row or card that holds it carries the accessible name.
Item {
    id: root
    property string url: ""
    property string identity: ""
    property real radius: MTokens.radius.s
    property bool round: false
    /** Placeholder colour when there is no URL (empty = the raised surface). */
    property color tint: Theme.surfaceRaised
    /** Placeholder glyph. */
    property string iconName: "album"

    Accessible.ignored: true

    Artwork {
        anchors.fill: parent
        visible: root.url !== ""
        url: root.url
        identity: root.identity
        round: root.round
        radius: root.round ? width / 2 : root.radius
        sizePx: Math.ceil(Math.max(root.width, root.height) * 2)
    }
    Rectangle {
        anchors.fill: parent
        visible: root.url === ""
        radius: root.round ? width / 2 : root.radius
        gradient: Gradient {
            GradientStop { position: 0; color: Qt.lighter(root.tint, 1.25) }
            GradientStop { position: 1; color: Qt.darker(root.tint, 1.35) }
        }
        Icon {
            anchors.centerIn: parent
            name: root.iconName
            size: Math.max(16, Math.min(parent.width, parent.height) * 0.36)
            color: Qt.rgba(1, 1, 1, 0.55)
        }
    }
}
