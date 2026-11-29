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
    /**
     * Extra entries for the shared TrackMenu, or null. `{ remove: function, removeText: string }`
     * adds a remove entry (a playlist you own: "Remove from this playlist").
     */
    property var menuExtras: null
    signal play()
    signal menuRequested(real x, real y)
    signal artistClicked(string artistId)
    signal albumClicked(string albumId)
    /** Ctrl+Up / Ctrl+Down on a row in a reorderable list (the queue, 9.8): -1 or +1. */
    signal moveRequested(int delta)
    /** Delete on a row in a list that can remove it (the queue). */
    signal removeRequested()

    /** The engine refused this track as Unplayable / RegionRestricted this session (7.14). */
    readonly property bool regionBlocked: PlayerBridge.unavailableRevision >= 0 && PlayerBridge.isUnavailable(track.videoId || "")
    readonly property bool playable: track.playable !== false && track.available !== false && !regionBlocked

    /** Emits menuRequested(x, y) and opens the shared menu there (x, y in this row's coordinates). */
    function openMenu(x, y) {
        menuRequested(x, y)
        if (autoMenu)
            ItemMenus.openTrack(track, control, x, y, menuExtras)
    }
    implicitHeight: 56
    hoverEnabled: true
    focusPolicy: rovingFocus ? Qt.ClickFocus : Qt.StrongFocus
    /**
     * Inside a ListView/GridView that is itself the Tab stop and moves with the arrow keys
     * (9.8): the row/card then takes focus only by click or from the view. Elsewhere (rows in
     * a Repeater) it is its own Tab stop and the arrow keys step to the previous/next one.
     */
    property bool rovingFocus: false
    /** Moves keyboard focus to the previous/next item in the Tab chain. */
    function stepFocus(forward) {
        const next = nextItemInFocusChain(forward)
        if (next && next !== control)
            next.forceActiveFocus(forward ? Qt.TabFocusReason : Qt.BacktabFocusReason)
    }
    Keys.onUpPressed: (event) => {
        if (event.modifiers & Qt.ControlModifier) { moveRequested(-1); return }
        if (rovingFocus) { event.accepted = false; return }
        stepFocus(false)
    }
    Keys.onDownPressed: (event) => {
        if (event.modifiers & Qt.ControlModifier) { moveRequested(1); return }
        if (rovingFocus) { event.accepted = false; return }
        stepFocus(true)
    }
    Keys.onDeletePressed: removeRequested()
    enabled: true
    opacity: playable ? 1.0 : 0.45
    Accessible.name: (track.title || "") + ", " + (track.artistsText || "") + (regionBlocked ? ", not available in your region" : playable ? "" : ", unavailable")
    onDoubleClicked: if (playable) play()
    Keys.onReturnPressed: if (playable) play()
    Keys.onEnterPressed: if (playable) play()
    Keys.onMenuPressed: openMenu(width - 40, height / 2)
    Keys.onPressed: (event) => {
        if (event.key === Qt.Key_F10 && (event.modifiers & Qt.ShiftModifier)) {
            openMenu(width - 40, height / 2)
            event.accepted = true
        }
    }
    Accessible.role: Accessible.ListItem
    Accessible.description: qsTr("Enter plays. Menu key or Shift+F10 for more actions.")

    background: Rectangle {
        radius: Theme.radius.s
        color: control.current ? Theme.pressed : control.hovered ? Theme.hover : "transparent"
        Behavior on color { ColorAnimation { duration: Theme.motion.fast } }
        FocusRing { shown: control.activeFocus; radius: Theme.radius.s + 2 }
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
                identity: control.track.videoId || "" // same song, new artwork: no skeleton in between (ADR-0188)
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
                focusPolicy: Qt.NoFocus // the row is the tab stop; Enter plays (9.8)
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
            opacity: control.hovered || (control.activeFocus && A11y.keyboardNavigation) ? 1 : 0
            Behavior on opacity { NumberAnimation { duration: Theme.motion.fast } }
            toolTip: qsTr("More actions")
            focusPolicy: Qt.NoFocus // Menu key or Shift+F10 on the row (9.8)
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
