import QtQuick
import QtQuick.Layouts
import QtQuick.Templates as T
import YtmDesktop

// One song in a list: index or artwork, title (+ explicit), artists, album, duration, like,
// and a menu button. Greyed out when `track.playable` is false (offline/unavailable, 5.7.3).
// `track` is a track map (same keys as the models).
T.ItemDelegate {
    id: control
    property var track: ({})
    property int number: -1        // > 0 shows "1, 2, 3..." instead of artwork (albums)
    property bool current: false    // the playing track
    property bool showAlbum: true
    signal play()
    signal menuRequested(real x, real y)
    signal artistClicked(string artistId)
    signal albumClicked(string albumId)

    readonly property bool playable: track.playable !== false && track.available !== false
    implicitHeight: 56
    hoverEnabled: true
    focusPolicy: Qt.StrongFocus
    enabled: true
    opacity: playable ? 1.0 : 0.45
    Accessible.name: (track.title || "") + ", " + (track.artistsText || "") + (playable ? "" : ", unavailable")
    onDoubleClicked: if (playable) play()
    Keys.onReturnPressed: if (playable) play()
    Keys.onMenuPressed: menuRequested(width - 40, height / 2)

    background: Rectangle {
        radius: Theme.radius.s
        color: control.current ? Theme.pressed : control.hovered ? Theme.hover : "transparent"
        FocusRing { visible: control.visualFocus; radius: Theme.radius.s + 2 }
    }

    contentItem: RowLayout {
        spacing: Theme.spacing.m
        Item {
            Layout.preferredWidth: 40
            Layout.preferredHeight: 40
            Text {
                textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
                anchors.centerIn: parent
                visible: control.number > 0 && !control.hovered
                text: control.number
                color: control.current ? Theme.accent : Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.font.body
            }
            Artwork {
                anchors.fill: parent
                visible: control.number <= 0
                url: control.track.thumbnail || ""
                sizePx: 120
                radius: Theme.radius.s
            }
            IconButton {
                anchors.centerIn: parent
                visible: control.hovered && control.playable
                iconName: "play"
                iconSize: 18
                width: 32
                height: 32
                toolTip: qsTr("Play %1").arg(control.track.title || "")
                onClicked: control.play()
            }
        }
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2
            RowLayout {
                spacing: Theme.spacing.xs
                Layout.fillWidth: true
                Text {
                    textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
                    Layout.fillWidth: true
                    text: control.track.title || ""
                    elide: Text.ElideRight
                    color: control.current ? Theme.accent : Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.font.body
                    font.weight: Font.Medium
                }
            }
            RowLayout {
                spacing: Theme.spacing.xs
                Icon {
                    visible: control.track.explicit === true
                    name: "explicit"
                    size: 14
                    color: Theme.textSecondary
                }
                Text {
                    textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
                    Layout.fillWidth: true
                    text: control.track.artistsText || ""
                    elide: Text.ElideRight
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.font.caption
                    TapHandler {
                        onTapped: {
                            const artists = control.track.artists || []
                            if (artists.length > 0 && artists[0].id)
                                control.artistClicked(artists[0].id)
                        }
                    }
                }
            }
        }
        Text {
            textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
            visible: control.showAlbum && control.width > 640
            Layout.preferredWidth: control.width * 0.25
            text: control.track.albumName || ""
            elide: Text.ElideRight
            color: Theme.textSecondary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.font.caption
            TapHandler { onTapped: if (control.track.albumId) control.albumClicked(control.track.albumId) }
        }
        Icon {
            visible: control.track.like === "like"
            name: "thumb-up-filled"
            size: 16
            color: Theme.textSecondary
        }
        Text {
            textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
            Layout.preferredWidth: 44
            horizontalAlignment: Text.AlignRight
            text: control.track.durationLabel || ""
            color: Theme.textSecondary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.font.caption
        }
        IconButton {
            iconName: "more"
            iconSize: 18
            width: 32
            height: 32
            opacity: control.hovered || control.visualFocus ? 1 : 0
            toolTip: qsTr("More actions")
            onClicked: control.menuRequested(x, y + height)
        }
    }

    TapHandler {
        acceptedButtons: Qt.RightButton
        onTapped: (point) => control.menuRequested(point.position.x, point.position.y)
    }
}
