import QtQuick
import QtQuick.Templates as T
import YtmDesktop

// A list row (14.5.4, MOBILE_UX.md sizes): `size` "oneLine" (56 dp), "song" (64 dp, 48 dp
// artwork) or "twoLine" (72 dp, 56 dp artwork). The whole row is one accessible node ("Song,
// title, by artist"); the ⋮ button is always shown (long-press alone isn't discoverable) and
// long-press does the same. Rows grow instead of clipping when the font scale goes up: the
// title wraps to two lines.
T.AbstractButton {
    id: control
    property string title: ""
    property string subtitle: ""
    /** Spoken before the title ("Song", "Album", "Playlist"); empty = nothing. */
    property string kindLabel: ""
    property string size: "song"
    /** "none", "icon", "artwork", "avatar" (round artwork) or "text" (an album's track number). */
    property string leading: size === "oneLine" ? "icon" : "artwork"
    property string iconName: ""
    /** What `leading: "text"` shows. */
    property string leadingText: ""
    property string artworkUrl: ""
    property color artworkTint: Theme.surfaceRaised
    /** Short text at the end (a duration). */
    property string trailingText: ""
    /** Extra trailing content (swatches, a check), before the ⋮. */
    property Component trailing: null
    property bool showMore: true
    /** Red text: a destructive action row. */
    property bool destructive: false
    /** Dimmed (not available offline, region-blocked). */
    property bool dimmed: false
    /**
     * The song this row stands for (14.7): it then shows its download ring, dims while it can't
     * play offline, and `activated` is a tap that may play it (a dimmed row explains instead).
     */
    property string trackId: ""
    /** The download's {state, progress}; pages with made-up content set it. */
    property var download: trackId !== "" && Actions.downloadActivity >= 0 ? Actions.downloadStatus(trackId) : ({})
    readonly property bool offlineBlocked: trackId !== "" && !MOffline.playable(trackId)
    /** What TalkBack adds for the download and the offline state. */
    readonly property string trackState: [ring.item ? ring.item.spoken : "", offlineBlocked ? qsTr("Not available offline") : ""].filter(s => s !== "").join(", ")
    /** The same actions as the gestures, for TalkBack and keyboards (ADR-0283). */
    property var a11yActions: showMore ? [{ name: qsTr("More options"), run: () => control.moreRequested(moreButton) }] : []

    /** ⋮ or a long-press: show the context sheet for this row. */
    signal moreRequested(Item anchor)
    /** A tap, unless the song can't play offline. */
    signal activated()
    onClicked: offlineBlocked ? MOffline.explain() : activated()

    readonly property int nominalHeight: size === "oneLine" ? MTokens.rowOneLine : size === "twoLine" ? MTokens.rowTwoLine : MTokens.rowSong
    readonly property int artSize: size === "twoLine" ? 56 : size === "song" ? MTokens.miniArtwork : 40

    implicitWidth: 360
    implicitHeight: Math.max(nominalHeight, texts.implicitHeight + 2 * MTokens.space.s)
    leftPadding: MTokens.space.l
    rightPadding: showMore ? MTokens.space.xs : MTokens.space.l
    focusPolicy: Qt.StrongFocus
    Accessible.role: Accessible.Button
    Accessible.name: (kindLabel !== "" ? kindLabel + ", " : "") + title + (subtitle !== "" ? ", " + subtitle : "") + (trailingText !== "" ? ", " + trailingText : "")
    Accessible.description: trackState
    Accessible.onPressAction: control.clicked()

    onPressAndHold: {
        if (!showMore)
            return
        MobilePlatform.haptic("longPress")
        moreRequested(control)
    }

    background: Item {
        MStateLayer { pressed: control.pressed }
        FocusRing { anchors.fill: parent; anchors.margins: 2; shown: control.visualFocus }
    }
    contentItem: Item {
        implicitHeight: texts.implicitHeight
        opacity: control.dimmed || control.offlineBlocked ? 0.5 : 1
        Item {
            id: lead
            width: control.leading === "none" ? 0 : control.leading === "icon" ? MTokens.icon : control.leading === "text" ? Math.max(MTokens.icon, number.implicitWidth) : control.artSize
            height: width
            anchors.verticalCenter: parent.verticalCenter
            Icon {
                anchors.centerIn: parent
                visible: control.leading === "icon"
                name: control.iconName
                size: MTokens.icon
                color: control.destructive ? Theme.danger : Theme.textSecondary
            }
            MText {
                id: number
                anchors.centerIn: parent
                visible: control.leading === "text"
                role: "body"
                secondary: true
                text: control.leadingText
            }
            MArtwork {
                anchors.fill: parent
                visible: control.leading === "artwork" || control.leading === "avatar"
                url: control.artworkUrl
                identity: control.title
                round: control.leading === "avatar"
                tint: control.artworkTint
                iconName: control.leading === "avatar" ? "person" : "album"
                radius: MTokens.radius.xs
            }
        }
        Column {
            id: texts
            anchors.left: lead.right
            anchors.leftMargin: control.leading === "none" ? 0 : MTokens.space.l
            anchors.right: trailingRow.left
            anchors.rightMargin: MTokens.space.s
            anchors.verticalCenter: parent.verticalCenter
            MText {
                objectName: "rowTitle"
                width: parent.width
                role: "titleSmall"
                text: control.title
                color: control.destructive ? Theme.danger : Theme.textPrimary
                wrapMode: Text.Wrap
                maximumLineCount: 2
            }
            MText {
                objectName: "rowSubtitle"
                width: parent.width
                visible: control.subtitle !== ""
                role: "body"
                secondary: true
                text: control.subtitle
                wrapMode: Text.Wrap
                maximumLineCount: 2
            }
        }
        Row {
            id: trailingRow
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            spacing: 0
            MText {
                visible: control.trailingText !== ""
                role: "caption"
                secondary: true
                text: control.trailingText
                anchors.verticalCenter: parent.verticalCenter
            }
            Loader {
                active: control.trailing !== null
                sourceComponent: control.trailing
                anchors.verticalCenter: parent.verticalCenter
            }
            Loader {
                id: ring
                objectName: "rowDownload"
                active: (control.download.state || "") !== ""
                visible: active
                anchors.verticalCenter: parent.verticalCenter
                sourceComponent: MDownloadRing {
                    status: control.download.state || ""
                    progress: control.download.progress || 0
                    onRetryRequested: Actions.setDownloaded({ videoId: control.trackId, title: control.title }, true)
                }
            }
            MIconButton {
                id: moreButton
                objectName: "rowMoreButton"
                visible: control.showMore
                iconName: "more"
                iconColor: Theme.textSecondary
                text: qsTr("More options for %1").arg(control.title)
                onClicked: control.moreRequested(moreButton)
            }
        }
    }
}
