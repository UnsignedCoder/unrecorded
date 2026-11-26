import QtQuick
import QtQuick.Layouts
import QtQuick.Templates as T
import YtmDesktop

// One song in a list: index or artwork, title (+ explicit), artists, album, duration, like,
// and a menu button. Greyed out when `track.playable` is false (offline/unavailable, 5.7.3), and
// marked "Not available in your region" once the engine reported it unplayable (7.14).
// `track` is a track map (same keys as the models). Right-click, the Menu key and the "more"
// button emit menuRequested and, unless `autoMenu` is false, open the shared TrackMenu (7.11).
T.ItemDelegate {
    id: control
    property var track: ({})
    property int number: -1        // > 0 shows "1, 2, 3..." instead of artwork (albums)
    property bool current: false    // the playing track
    property bool showAlbum: true
    /** Open the shared TrackMenu (ItemMenus) on menu requests; false = the page handles menuRequested itself. */
    property bool autoMenu: true
    signal play()
    signal menuRequested(real x, real y)
    signal artistClicked(string artistId)
    signal albumClicked(string albumId)

    /** The engine refused this track as Unplayable / RegionRestricted this session (7.14). */
    readonly property bool regionBlocked: PlayerBridge.unavailableRevision >= 0 && PlayerBridge.isUnavailable(track.videoId || "")
    readonly property bool playable: track.playable !== false && track.available !== false && !regionBlocked

    /** Emits menuRequested(x, y) and opens the shared menu there (x, y in this row's coordinates). */
    function openMenu(x, y) {
        menuRequested(x, y)
        if (autoMenu)
            ItemMenus.openTrack(track, control, x, y)
    }
    implicitHeight: 56
    hoverEnabled: true
    focusPolicy: Qt.StrongFocus
    enabled: true
    opacity: playable ? 1.0 : 0.45
    Accessible.name: (track.title || "") + ", " + (track.artistsText || "") + (regionBlocked ? ", not available in your region" : playable ? "" : ", unavailable")
    onDoubleClicked: if (playable) play()
    Keys.onReturnPressed: if (playable) play()
    Keys.onMenuPressed: openMenu(width - 40, height / 2)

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
                    text: control.regionBlocked ? qsTr("Not available in your region") : (control.track.artistsText || "")
                    elide: Text.ElideRight
                    color: control.regionBlocked ? Theme.danger : Theme.textSecondary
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
            visible: control.track.downloaded === true // offline pin (7.7.1)
            name: "downloaded"
            size: 16
            color: Theme.accent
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
            onClicked: {
                const p = mapToItem(control, 0, height)
                control.openMenu(p.x, p.y)
            }
        }
    }

    TapHandler {
        acceptedButtons: Qt.RightButton
        onTapped: (point) => control.openMenu(point.position.x, point.position.y)
    }
}
